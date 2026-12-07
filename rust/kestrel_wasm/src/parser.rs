//! WebAssembly 1.0 binary parser and bytecode decoder.

use crate::types::*;
use alloc::string::String;
use alloc::vec::Vec;

struct Reader<'a> {
    data: &'a [u8],
    pos: usize,
}

impl<'a> Reader<'a> {
    fn new(data: &'a [u8]) -> Self {
        Self { data, pos: 0 }
    }
    fn left(&self) -> usize {
        self.data.len() - self.pos
    }
    fn done(&self) -> bool {
        self.pos == self.data.len()
    }
    fn byte(&mut self) -> WasmResult<u8> {
        if self.pos == self.data.len() {
            return Err(WasmError::new("truncated input"));
        }
        let out = self.data[self.pos];
        self.pos += 1;
        Ok(out)
    }
    fn bytes(&mut self, n: usize) -> WasmResult<&'a [u8]> {
        if self.left() < n {
            return Err(WasmError::new("truncated input"));
        }
        let out = &self.data[self.pos..self.pos + n];
        self.pos += n;
        Ok(out)
    }
    fn u32(&mut self) -> WasmResult<u32> {
        let mut out = 0u32;
        for shift in (0..35).step_by(7) {
            let b = self.byte()?;
            if shift == 28 && b & 0x70 != 0 {
                return Err(WasmError::new("invalid u32 LEB128"));
            }
            out |= ((b & 0x7f) as u32) << shift;
            if b & 0x80 == 0 {
                return Ok(out);
            }
        }
        Err(WasmError::new("invalid u32 LEB128"))
    }
    fn i32(&mut self) -> WasmResult<i32> {
        Ok(self.i64n(32)? as i32)
    }
    fn i64(&mut self) -> WasmResult<i64> {
        self.i64n(64)
    }
    fn i64n(&mut self, bits: u32) -> WasmResult<i64> {
        let mut out = 0i64;
        let mut shift = 0;
        loop {
            let b = self.byte()?;
            out |= ((b & 0x7f) as i64) << shift;
            shift += 7;
            if b & 0x80 == 0 {
                if shift < bits && b & 0x40 != 0 {
                    out |= -1i64 << shift;
                }
                return Ok(out);
            }
            if shift >= bits + 7 {
                return Err(WasmError::new("invalid signed LEB128"));
            }
        }
    }
    fn f32(&mut self) -> WasmResult<f32> {
        let b = self.bytes(4)?;
        Ok(f32::from_le_bytes([b[0], b[1], b[2], b[3]]))
    }
    fn f64(&mut self) -> WasmResult<f64> {
        let b = self.bytes(8)?;
        let mut a = [0u8; 8];
        a.copy_from_slice(b);
        Ok(f64::from_le_bytes(a))
    }
    fn name(&mut self) -> WasmResult<String> {
        let n = self.u32()? as usize;
        if n > 4096 {
            return Err(WasmError::new("name too long"));
        }
        let b = self.bytes(n)?;
        core::str::from_utf8(b)
            .map(String::from)
            .map_err(|_| WasmError::new("invalid UTF-8 name"))
    }
}

fn valtype(r: &mut Reader<'_>) -> WasmResult<ValType> {
    match r.byte()? {
        0x7f => Ok(ValType::I32),
        0x7e => Ok(ValType::I64),
        0x7d => Ok(ValType::F32),
        0x7c => Ok(ValType::F64),
        _ => Err(WasmError::new("invalid value type")),
    }
}

fn limits(r: &mut Reader<'_>) -> WasmResult<Limits> {
    let flag = r.byte()?;
    if flag > 1 {
        return Err(WasmError::new("invalid limits flag"));
    }
    let min = r.u32()?;
    let max = if flag == 1 { Some(r.u32()?) } else { None };
    if max.is_some_and(|m| m < min) {
        return Err(WasmError::new("invalid limits"));
    }
    Ok(Limits { min, max })
}

fn blocktype(r: &mut Reader<'_>) -> WasmResult<usize> {
    match r.byte()? {
        0x40 => Ok(0),
        0x7c..=0x7f => Ok(1),
        _ => Err(WasmError::new("unsupported block type")),
    }
}

fn init_expr(r: &mut Reader<'_>) -> WasmResult<InitExpr> {
    let out = match r.byte()? {
        0x23 => InitExpr::Global(r.u32()?),
        0x41 => InitExpr::Const(Val::I32(r.i32()?)),
        0x42 => InitExpr::Const(Val::I64(r.i64()?)),
        0x43 => InitExpr::Const(Val::F32(r.f32()?)),
        0x44 => InitExpr::Const(Val::F64(r.f64()?)),
        _ => return Err(WasmError::new("invalid initializer expression")),
    };
    if r.byte()? != 0x0b {
        return Err(WasmError::new("unterminated initializer"));
    }
    Ok(out)
}

#[derive(Clone, Copy)]
struct ControlInfo {
    start: usize,
    end: usize,
    is_loop: bool,
}
#[derive(Clone, Copy)]
struct ControlOpen {
    id: usize,
    op_index: usize,
    else_index: Option<usize>,
    is_loop: bool,
    is_if: bool,
}

fn memarg(r: &mut Reader<'_>) -> WasmResult<u32> {
    let _align = r.u32()?;
    r.u32()
}

fn branch_target(open: &[ControlOpen], depth: usize) -> WasmResult<BranchTarget> {
    if depth > open.len() {
        return Err(WasmError::new("invalid branch depth"));
    }
    if depth == open.len() {
        return Ok(BranchTarget {
            pc: usize::MAX,
            is_loop: false,
            is_return: true,
        });
    }
    let frame = open[open.len() - 1 - depth];
    Ok(BranchTarget {
        pc: frame.id,
        is_loop: frame.is_loop,
        is_return: false,
    })
}

fn parse_ops(r: &mut Reader<'_>) -> WasmResult<Vec<Op>> {
    let mut ops = Vec::new();
    let mut infos: Vec<ControlInfo> = Vec::new();
    let mut open: Vec<ControlOpen> = Vec::new();
    let mut terminated = false;
    while !r.done() && !terminated {
        let opcode = r.byte()?;
        let index = ops.len();
        let item = match opcode {
            0x00 => Op::Unreachable,
            0x01 => Op::Nop,
            0x02..=0x04 => {
                let arity = blocktype(r)?;
                let id = infos.len();
                let is_loop = opcode == 0x03;
                infos.push(ControlInfo {
                    start: if is_loop { index + 1 } else { index },
                    end: usize::MAX,
                    is_loop,
                });
                open.push(ControlOpen {
                    id,
                    op_index: index,
                    else_index: None,
                    is_loop,
                    is_if: opcode == 0x04,
                });
                if opcode == 0x02 {
                    Op::Block {
                        end: usize::MAX,
                        arity,
                    }
                } else if is_loop {
                    Op::Loop {
                        end: usize::MAX,
                        arity,
                    }
                } else {
                    Op::If {
                        else_pc: None,
                        end: usize::MAX,
                        arity,
                    }
                }
            }
            0x05 => {
                let Some(top) = open.last_mut() else {
                    return Err(WasmError::new("else without if"));
                };
                if !top.is_if || top.else_index.is_some() {
                    return Err(WasmError::new("invalid else"));
                }
                top.else_index = Some(index);
                Op::Else { end: usize::MAX }
            }
            0x0b => {
                if let Some(top) = open.pop() {
                    infos[top.id].end = index;
                    match &mut ops[top.op_index] {
                        Op::Block { end, .. } | Op::Loop { end, .. } => *end = index,
                        Op::If { end, else_pc, .. } => {
                            *end = index;
                            *else_pc = top.else_index;
                        }
                        _ => return Err(WasmError::new("internal control mismatch")),
                    }
                    if let Some(else_index) = top.else_index {
                        if let Op::Else { end } = &mut ops[else_index] {
                            *end = index;
                        }
                    }
                } else {
                    terminated = true;
                }
                Op::End
            }
            0x0c => {
                let depth = r.u32()? as usize;
                Op::Br {
                    target: branch_target(&open, depth)?,
                    depth,
                }
            }
            0x0d => {
                let depth = r.u32()? as usize;
                Op::BrIf {
                    target: branch_target(&open, depth)?,
                    depth,
                }
            }
            0x0e => {
                let n = r.u32()? as usize;
                if n > 1024 {
                    return Err(WasmError::new("br_table too large"));
                }
                let mut targets = Vec::new();
                let mut depths = Vec::new();
                for _ in 0..n {
                    let depth = r.u32()? as usize;
                    targets.push(branch_target(&open, depth)?);
                    depths.push(depth);
                }
                let default_depth = r.u32()? as usize;
                Op::BrTable {
                    targets,
                    depths,
                    default: branch_target(&open, default_depth)?,
                    default_depth,
                }
            }
            0x0f => Op::Return,
            0x10 => Op::Call(r.u32()?),
            0x11 => {
                let ty = r.u32()?;
                if r.byte()? != 0 {
                    return Err(WasmError::new("invalid call_indirect table"));
                }
                Op::CallIndirect(ty)
            }
            0x1a => Op::Drop,
            0x1b => Op::Select,
            0x20 => Op::LocalGet(r.u32()?),
            0x21 => Op::LocalSet(r.u32()?),
            0x22 => Op::LocalTee(r.u32()?),
            0x23 => Op::GlobalGet(r.u32()?),
            0x24 => Op::GlobalSet(r.u32()?),
            0x28..=0x35 => Op::Load {
                op: opcode,
                offset: memarg(r)?,
            },
            0x36..=0x3e => Op::Store {
                op: opcode,
                offset: memarg(r)?,
            },
            0x3f => {
                if r.byte()? != 0 {
                    return Err(WasmError::new("invalid memory.size"));
                }
                Op::MemorySize
            }
            0x40 => {
                if r.byte()? != 0 {
                    return Err(WasmError::new("invalid memory.grow"));
                }
                Op::MemoryGrow
            }
            0x41 => Op::I32Const(r.i32()?),
            0x42 => Op::I64Const(r.i64()?),
            0x43 => Op::F32Const(r.f32()?),
            0x44 => Op::F64Const(r.f64()?),
            0x45..=0xc4 => Op::Numeric(opcode),
            _ => return Err(WasmError::new("unknown opcode")),
        };
        ops.push(item);
    }
    if !terminated || !open.is_empty() {
        return Err(WasmError::new("unbalanced control flow"));
    }
    for op in &mut ops {
        match op {
            Op::Br { target, .. } | Op::BrIf { target, .. } => patch_target(target, &infos)?,
            Op::BrTable {
                targets, default, ..
            } => {
                for target in targets {
                    patch_target(target, &infos)?;
                }
                patch_target(default, &infos)?;
            }
            _ => {}
        }
    }
    Ok(ops)
}

fn patch_target(target: &mut BranchTarget, infos: &[ControlInfo]) -> WasmResult<()> {
    if target.is_return {
        return Ok(());
    }
    let info = infos
        .get(target.pc)
        .ok_or_else(|| WasmError::new("invalid branch target"))?;
    if info.end == usize::MAX {
        return Err(WasmError::new("unterminated branch target"));
    }
    target.is_loop = info.is_loop;
    target.pc = if info.is_loop { info.start } else { info.end };
    Ok(())
}

fn functype(r: &mut Reader<'_>) -> WasmResult<FuncType> {
    if r.byte()? != 0x60 {
        return Err(WasmError::new("invalid function type"));
    }
    let n = r.u32()? as usize;
    if n > MAX_LOCALS {
        return Err(WasmError::new("too many parameters"));
    }
    let mut params = Vec::new();
    for _ in 0..n {
        params.push(valtype(r)?);
    }
    let n = r.u32()?;
    if n > 1 {
        return Err(WasmError::new("multi-result unsupported"));
    }
    let result = if n == 1 { Some(valtype(r)?) } else { None };
    Ok(FuncType { params, result })
}

fn vec_count(r: &mut Reader<'_>, max: usize, what: &str) -> WasmResult<usize> {
    let n = r.u32()? as usize;
    if n > max {
        return Err(WasmError::new(what));
    }
    Ok(n)
}

fn validate_function(module: &Module, func: &Function, total_funcs: usize) -> WasmResult<()> {
    let ty = module
        .types
        .get(func.type_idx as usize)
        .ok_or_else(|| WasmError::new("invalid function type"))?;
    let local_count = ty.params.len() + func.locals.len();
    for op in &func.ops {
        match op {
            Op::LocalGet(i) | Op::LocalSet(i) | Op::LocalTee(i) => {
                if *i as usize >= local_count {
                    return Err(WasmError::new("invalid local index"));
                }
            }
            Op::GlobalGet(i) | Op::GlobalSet(i) => {
                if *i as usize
                    >= module.globals.len()
                        + module
                            .imports
                            .iter()
                            .filter(|x| matches!(x.desc, ImportDesc::Global(_)))
                            .count()
                {
                    return Err(WasmError::new("invalid global index"));
                }
            }
            Op::Call(i) => {
                if *i as usize >= total_funcs {
                    return Err(WasmError::new("invalid function index"));
                }
            }
            Op::CallIndirect(i) => {
                if *i as usize >= module.types.len() {
                    return Err(WasmError::new("invalid indirect type"));
                }
                let has_imported_table = module
                    .imports
                    .iter()
                    .any(|x| matches!(x.desc, ImportDesc::Table(_)));
                if module.table.is_none() && !has_imported_table {
                    return Err(WasmError::new("call_indirect without table"));
                }
            }
            Op::Load { .. } | Op::Store { .. } | Op::MemorySize | Op::MemoryGrow
                if module.memory.is_none()
                    && !module
                        .imports
                        .iter()
                        .any(|x| matches!(x.desc, ImportDesc::Memory(_))) =>
            {
                return Err(WasmError::new("memory instruction without memory"));
            }
            _ => {}
        }
    }
    Ok(())
}

/// Parses and validates a WebAssembly 1.0 binary module.
pub fn parse_module(bytes: &[u8]) -> WasmResult<Module> {
    if bytes.len() > MAX_BYTES {
        return Err(WasmError::new("module too large"));
    }
    let mut r = Reader::new(bytes);
    if r.bytes(4)? != b"\0asm" {
        return Err(WasmError::new("bad magic"));
    }
    if r.bytes(4)? != [1, 0, 0, 0] {
        return Err(WasmError::new("unsupported version"));
    }
    let mut module = Module::default();
    let mut last_id = 0u8;
    let mut func_types = Vec::new();
    while !r.done() {
        let id = r.byte()?;
        let size = r.u32()? as usize;
        if size > r.left() {
            return Err(WasmError::new("truncated section"));
        }
        let mut s = Reader::new(r.bytes(size)?);
        if id != 0 {
            if id > 11 {
                return Err(WasmError::new("unknown section"));
            }
            if id <= last_id {
                return Err(WasmError::new("out-of-order section"));
            }
            last_id = id;
        }
        match id {
            0 => {}
            1 => {
                let n = vec_count(&mut s, MAX_TYPES, "too many types")?;
                for _ in 0..n {
                    module.types.push(functype(&mut s)?);
                }
            }
            2 => {
                let n = vec_count(&mut s, MAX_FUNCS, "too many imports")?;
                for _ in 0..n {
                    let module_name = s.name()?;
                    let field = s.name()?;
                    let kind = s.byte()?;
                    let desc = match kind {
                        0 => ImportDesc::Func(s.u32()?),
                        1 => {
                            if s.byte()? != 0x70 {
                                return Err(WasmError::new("invalid table type"));
                            }
                            ImportDesc::Table(limits(&mut s)?)
                        }
                        2 => ImportDesc::Memory(limits(&mut s)?),
                        3 => ImportDesc::Global(GlobalType {
                            ty: valtype(&mut s)?,
                            mutable: s.byte()? != 0,
                        }),
                        _ => return Err(WasmError::new("invalid import kind")),
                    };
                    module.imports.push(Import {
                        module: module_name,
                        name: field,
                        desc,
                    });
                }
            }
            3 => {
                let n = vec_count(&mut s, MAX_FUNCS, "too many functions")?;
                for _ in 0..n {
                    func_types.push(s.u32()?);
                }
            }
            4 => {
                let n = vec_count(&mut s, 1, "too many tables")?;
                if n == 1 {
                    if s.byte()? != 0x70 {
                        return Err(WasmError::new("invalid table type"));
                    }
                    let lim = limits(&mut s)?;
                    if lim.min as usize > MAX_TABLE_ELEMS {
                        return Err(WasmError::new("table too large"));
                    }
                    module.table = Some(lim);
                }
            }
            5 => {
                let n = vec_count(&mut s, 1, "too many memories")?;
                if n == 1 {
                    let lim = limits(&mut s)?;
                    if lim.min > MAX_MEM_PAGES || lim.max.is_some_and(|m| m > MAX_MEM_PAGES) {
                        return Err(WasmError::new("memory too large"));
                    }
                    module.memory = Some(lim);
                }
            }
            6 => {
                let n = vec_count(&mut s, 1024, "too many globals")?;
                for _ in 0..n {
                    let ty = GlobalType {
                        ty: valtype(&mut s)?,
                        mutable: s.byte()? != 0,
                    };
                    let init = init_expr(&mut s)?;
                    module.globals.push(GlobalDef { ty, init });
                }
            }
            7 => {
                let n = vec_count(&mut s, 1024, "too many exports")?;
                for _ in 0..n {
                    let name = s.name()?;
                    let kind = match s.byte()? {
                        0 => ExportKind::Func,
                        1 => ExportKind::Table,
                        2 => ExportKind::Memory,
                        3 => ExportKind::Global,
                        _ => return Err(WasmError::new("invalid export kind")),
                    };
                    module.exports.push(ExportName {
                        name,
                        kind,
                        index: s.u32()?,
                    });
                }
            }
            8 => module.start = Some(s.u32()?),
            9 => {
                let n = vec_count(&mut s, 256, "too many element segments")?;
                for _ in 0..n {
                    if s.u32()? != 0 {
                        return Err(WasmError::new("unsupported element segment"));
                    }
                    let offset = init_expr(&mut s)?;
                    let count = vec_count(&mut s, MAX_TABLE_ELEMS, "too many elements")?;
                    let mut funcs = Vec::new();
                    for _ in 0..count {
                        funcs.push(s.u32()?);
                    }
                    module.elems.push(Elem { offset, funcs });
                }
            }
            10 => {
                let n = vec_count(&mut s, MAX_FUNCS, "too many function bodies")?;
                if n != func_types.len() {
                    return Err(WasmError::new("function/code count mismatch"));
                }
                for type_idx in func_types.iter().copied() {
                    let body_size = s.u32()? as usize;
                    if body_size > s.left() {
                        return Err(WasmError::new("truncated function body"));
                    }
                    let mut b = Reader::new(s.bytes(body_size)?);
                    let local_groups = vec_count(&mut b, MAX_LOCALS, "too many locals")?;
                    let mut locals = Vec::new();
                    for _ in 0..local_groups {
                        let count = b.u32()?;
                        let ty = valtype(&mut b)?;
                        if locals.len() + count as usize > MAX_LOCALS {
                            return Err(WasmError::new("too many locals"));
                        }
                        for _ in 0..count {
                            locals.push(ty);
                        }
                    }
                    let ops = parse_ops(&mut b)?;
                    if type_idx as usize >= module.types.len() {
                        return Err(WasmError::new("invalid function type"));
                    }
                    if !b.done() {
                        return Err(WasmError::new("trailing function body bytes"));
                    }
                    module.funcs.push(Function {
                        type_idx,
                        locals,
                        ops,
                    });
                }
            }
            11 => {
                let n = vec_count(&mut s, 256, "too many data segments")?;
                for _ in 0..n {
                    if s.u32()? != 0 {
                        return Err(WasmError::new("unsupported data segment"));
                    }
                    let offset = init_expr(&mut s)?;
                    let count = vec_count(&mut s, MAX_BYTES, "data segment too large")?;
                    module.datas.push(Data {
                        offset,
                        bytes: s.bytes(count)?.to_vec(),
                    });
                }
            }
            _ => unreachable!(),
        }
        if id != 0 && !s.done() {
            return Err(WasmError::new("section size mismatch"));
        }
    }
    let imported_funcs = module
        .imports
        .iter()
        .filter(|i| matches!(i.desc, ImportDesc::Func(_)))
        .count();
    if module.funcs.len() + imported_funcs > MAX_FUNCS {
        return Err(WasmError::new("too many functions"));
    }
    let total_funcs = imported_funcs + module.funcs.len();
    for func in &module.funcs {
        validate_function(&module, func, total_funcs)?;
    }
    Ok(module)
}
