//! Explicit-stack, non-recursive WebAssembly interpreter.

use crate::float;
use crate::types::*;
use alloc::vec::Vec;
use core::ffi::c_void;

#[derive(Clone, Copy, Debug)]
pub struct GlobalCell {
    pub value: Val,
    pub mutable: bool,
}

/// A fully independent WebAssembly module instance.
pub struct Instance {
    module: Module,
    pub memory: Vec<u8>,
    mem_max: Option<u32>,
    pub globals: Vec<GlobalCell>,
    pub table: Vec<Option<u32>>,
    host_cb: Option<KwasmHostCall>,
    host_ctx: *mut c_void,
}

#[derive(Clone, Copy)]
struct Label {
    base: usize,
    arity: usize,
}

struct CallFrame {
    pc: usize,
    local_func_idx: usize,
    locals_base: usize,
    value_base: usize,
    label_base: usize,
    result: Option<ValType>,
}

fn err<T>(msg: &str) -> WasmResult<T> {
    Err(WasmError::new(msg))
}

impl Instance {
    /// Creates an instance, initializes state, and runs the start function.
    pub fn new(
        module: &Module,
        host_cb: Option<KwasmHostCall>,
        host_ctx: *mut c_void,
        fuel_limit: u64,
    ) -> WasmResult<Self> {
        if module
            .imports
            .iter()
            .any(|i| !matches!(i.desc, ImportDesc::Func(_)))
        {
            return err("only function imports are supported");
        }
        if host_cb.is_none()
            && module
                .imports
                .iter()
                .any(|i| matches!(i.desc, ImportDesc::Func(_)))
        {
            return err("missing host import callback");
        }
        let mem_lim = module.memory.unwrap_or(Limits {
            min: 0,
            max: Some(0),
        });
        let mut inst = Self {
            module: module.clone(),
            memory: alloc::vec![0; mem_lim.min as usize * PAGE_SIZE],
            mem_max: mem_lim.max.or(Some(MAX_MEM_PAGES)),
            globals: Vec::new(),
            table: alloc::vec![None; module.table.map_or(0, |t| t.min) as usize],
            host_cb,
            host_ctx,
        };
        for global in &inst.module.globals.clone() {
            let value = inst.eval_init(&global.init)?;
            if value.ty() != global.ty.ty {
                return err("global initializer type mismatch");
            }
            inst.globals.push(GlobalCell {
                value,
                mutable: global.ty.mutable,
            });
        }
        for elem in &inst.module.elems.clone() {
            let offset = match inst.eval_init(&elem.offset)? {
                Val::I32(v) if v >= 0 => v as usize,
                _ => return err("invalid element offset"),
            };
            if offset + elem.funcs.len() > inst.table.len() {
                return err("element segment out of bounds");
            }
            for (i, func) in elem.funcs.iter().copied().enumerate() {
                if !inst.valid_func(func) {
                    return err("invalid element function");
                }
                inst.table[offset + i] = Some(func);
            }
        }
        for data in &inst.module.datas.clone() {
            let offset = match inst.eval_init(&data.offset)? {
                Val::I32(v) if v >= 0 => v as usize,
                _ => return err("invalid data offset"),
            };
            if offset + data.bytes.len() > inst.memory.len() {
                return err("data segment out of bounds");
            }
            inst.memory[offset..offset + data.bytes.len()].copy_from_slice(&data.bytes);
        }
        if let Some(start) = inst.module.start {
            let ty = inst.func_type(start)?;
            if !ty.params.is_empty() || ty.result.is_some() {
                return err("invalid start function type");
            }
            let args = Vec::new();
            inst.execute(start, &args, fuel_limit)?;
        }
        Ok(inst)
    }

    fn eval_init(&self, init: &InitExpr) -> WasmResult<Val> {
        match *init {
            InitExpr::Const(v) => Ok(v),
            InitExpr::Global(i) => self
                .globals
                .get(i as usize)
                .map(|g| g.value)
                .ok_or_else(|| WasmError::new("invalid initializer global")),
        }
    }

    fn valid_func(&self, idx: u32) -> bool {
        let imported = self
            .module
            .imports
            .iter()
            .filter(|i| matches!(i.desc, ImportDesc::Func(_)))
            .count();
        (idx as usize) < imported + self.module.funcs.len()
    }

    fn imported_func(&self, idx: u32) -> Option<(usize, u32)> {
        let mut n = 0usize;
        for (import_idx, import) in self.module.imports.iter().enumerate() {
            if let ImportDesc::Func(ty) = import.desc {
                if n == idx as usize {
                    return Some((import_idx, ty));
                }
                n += 1;
            }
        }
        None
    }

    pub fn func_type(&self, idx: u32) -> WasmResult<FuncType> {
        if let Some((_, ty)) = self.imported_func(idx) {
            return self
                .module
                .types
                .get(ty as usize)
                .cloned()
                .ok_or_else(|| WasmError::new("invalid import type"));
        }
        let imported = self
            .module
            .imports
            .iter()
            .filter(|i| matches!(i.desc, ImportDesc::Func(_)))
            .count();
        let local = idx as usize - imported;
        let func = self
            .module
            .funcs
            .get(local)
            .ok_or_else(|| WasmError::new("invalid function index"))?;
        self.module
            .types
            .get(func.type_idx as usize)
            .cloned()
            .ok_or_else(|| WasmError::new("invalid function type"))
    }

    /// Invokes a function in the flat interpreter loop.
    pub fn execute(
        &mut self,
        func_idx: u32,
        args: &[Val],
        mut fuel: u64,
    ) -> WasmResult<Option<Val>> {
        let ty = self.func_type(func_idx)?;
        if ty.params.len() != args.len() {
            return err("argument count mismatch");
        }
        for (want, got) in ty.params.iter().zip(args.iter()) {
            if *want != got.ty() {
                return err("argument type mismatch");
            }
        }
        let mut values: Vec<Val> = Vec::new();
        let mut labels: Vec<Label> = Vec::new();
        let mut frames: Vec<CallFrame> = Vec::new();
        let mut locals: Vec<Val> = Vec::new();
        if let Some(v) = self.push_frame(
            func_idx,
            args.to_vec(),
            &mut frames,
            &mut locals,
            labels.len(),
            values.len(),
        )? {
            return Ok(Some(v));
        }
        let mut final_result = None;
        while let Some(frame_index) = frames.len().checked_sub(1) {
            if fuel == 0 {
                return err("fuel exhausted");
            }
            fuel -= 1;
            if values.len() > MAX_STACK {
                return err("operand stack overflow");
            }
            if labels.len() > MAX_LABELS {
                return err("label stack overflow");
            }
            let mut finish = false;
            let mut call: Option<(u32, Vec<Val>)> = None;
            {
                let frame = &mut frames[frame_index];
                let op = if frame.pc >= self.module.funcs[frame.local_func_idx].ops.len() {
                    None
                } else {
                    Some(self.module.funcs[frame.local_func_idx].ops[frame.pc].clone())
                };
                if op.is_none() {
                    finish = true;
                }
                if !finish {
                    let op = op.ok_or_else(|| WasmError::new("missing instruction"))?;
                    frame.pc += 1;
                    match op {
                        Op::Unreachable => return err("unreachable"),
                        Op::Nop => {}
                        Op::Block { arity, .. } => labels.push(Label {
                            base: values.len(),
                            arity,
                        }),
                        Op::Loop { arity, .. } => labels.push(Label {
                            base: values.len(),
                            arity,
                        }),
                        Op::If {
                            else_pc,
                            end,
                            arity,
                        } => {
                            let cond = pop_i32(&mut values)?;
                            labels.push(Label {
                                base: values.len(),
                                arity,
                            });
                            if cond == 0 {
                                frame.pc = else_pc.map_or(end, |p| p + 1);
                            }
                        }
                        Op::Else { end } => {
                            let label = *labels
                                .last()
                                .ok_or_else(|| WasmError::new("missing label"))?;
                            normalize_values(&mut values, label)?;
                            frame.pc = end;
                        }
                        Op::End => {
                            if labels.len() == frame.label_base {
                                finish = true;
                            } else {
                                let label = labels
                                    .pop()
                                    .ok_or_else(|| WasmError::new("missing label"))?;
                                normalize_values(&mut values, label)?;
                            }
                        }
                        Op::Br { target, depth } => {
                            branch(frame, &mut labels, &mut values, target, depth)?
                        }
                        Op::BrIf { target, depth } => {
                            if pop_i32(&mut values)? != 0 {
                                branch(frame, &mut labels, &mut values, target, depth)?;
                            }
                        }
                        Op::BrTable {
                            targets,
                            depths,
                            default,
                            default_depth,
                        } => {
                            let index = pop_i32(&mut values)?;
                            let (target, depth) = if index >= 0 && (index as usize) < targets.len()
                            {
                                (targets[index as usize], depths[index as usize])
                            } else {
                                (default, default_depth)
                            };
                            branch(frame, &mut labels, &mut values, target, depth)?;
                        }
                        Op::Return => finish = true,
                        Op::Call(idx) => {
                            let ty = self.func_type(idx)?;
                            let args = pop_args(&mut values, &ty.params)?;
                            call = Some((idx, args));
                        }
                        Op::CallIndirect(type_idx) => {
                            let elem = pop_i32(&mut values)?;
                            if elem < 0 {
                                return err("undefined table element");
                            }
                            let target = self
                                .table
                                .get(elem as usize)
                                .copied()
                                .flatten()
                                .ok_or_else(|| WasmError::new("uninitialized table element"))?;
                            let actual = self.func_type(target)?;
                            let want = self
                                .module
                                .types
                                .get(type_idx as usize)
                                .cloned()
                                .ok_or_else(|| WasmError::new("invalid indirect type"))?;
                            if actual != want {
                                return err("indirect call type mismatch");
                            }
                            let args = pop_args(&mut values, &want.params)?;
                            call = Some((target, args));
                        }
                        Op::Drop => {
                            pop(&mut values)?;
                        }
                        Op::Select => {
                            let cond = pop_i32(&mut values)?;
                            let b = pop(&mut values)?;
                            let a = pop(&mut values)?;
                            if a.ty() != b.ty() {
                                return err("select type mismatch");
                            }
                            values.push(if cond != 0 { a } else { b });
                        }
                        Op::LocalGet(i) => {
                            let index = frame.locals_base + i as usize;
                            values.push(
                                *locals
                                    .get(index)
                                    .ok_or_else(|| WasmError::new("invalid local"))?,
                            );
                        }
                        Op::LocalSet(i) => {
                            let v = pop(&mut values)?;
                            let index = frame.locals_base + i as usize;
                            let slot = locals
                                .get_mut(index)
                                .ok_or_else(|| WasmError::new("invalid local"))?;
                            if slot.ty() != v.ty() {
                                return err("local type mismatch");
                            }
                            *slot = v;
                        }
                        Op::LocalTee(i) => {
                            let v = *values
                                .last()
                                .ok_or_else(|| WasmError::new("stack underflow"))?;
                            let index = frame.locals_base + i as usize;
                            let slot = locals
                                .get_mut(index)
                                .ok_or_else(|| WasmError::new("invalid local"))?;
                            if slot.ty() != v.ty() {
                                return err("local type mismatch");
                            }
                            *slot = v;
                        }
                        Op::GlobalGet(i) => values.push(
                            self.globals
                                .get(i as usize)
                                .ok_or_else(|| WasmError::new("invalid global"))?
                                .value,
                        ),
                        Op::GlobalSet(i) => {
                            let v = pop(&mut values)?;
                            let g = self
                                .globals
                                .get_mut(i as usize)
                                .ok_or_else(|| WasmError::new("invalid global"))?;
                            if !g.mutable {
                                return err("immutable global");
                            }
                            if g.value.ty() != v.ty() {
                                return err("global type mismatch");
                            }
                            g.value = v;
                        }
                        Op::Load { op, offset } => {
                            let addr = pop_i32(&mut values)?;
                            let v = self.load(op, addr, offset)?;
                            values.push(v);
                        }
                        Op::Store { op, offset } => {
                            let value = pop(&mut values)?;
                            let addr = pop_i32(&mut values)?;
                            self.store(op, addr, offset, value)?;
                        }
                        Op::MemorySize => {
                            values.push(Val::I32((self.memory.len() / PAGE_SIZE) as i32))
                        }
                        Op::MemoryGrow => {
                            let delta = pop_i32(&mut values)?;
                            values.push(Val::I32(self.grow_memory(if delta < 0 {
                                u32::MAX
                            } else {
                                delta as u32
                            })));
                        }
                        Op::I32Const(v) => values.push(Val::I32(v)),
                        Op::I64Const(v) => values.push(Val::I64(v)),
                        Op::F32Const(v) => values.push(Val::F32(v)),
                        Op::F64Const(v) => values.push(Val::F64(v)),
                        Op::Numeric(op) => numeric(op, &mut values)?,
                    }
                }
            }
            if let Some((idx, args)) = call {
                if let Some(v) = self.push_frame(
                    idx,
                    args,
                    &mut frames,
                    &mut locals,
                    labels.len(),
                    values.len(),
                )? {
                    values.push(v);
                }
            } else if finish {
                let frame = frames
                    .pop()
                    .ok_or_else(|| WasmError::new("missing frame"))?;
                labels.truncate(frame.label_base);
                locals.truncate(frame.locals_base);
                let result = if let Some(ty) = frame.result {
                    let v = pop(&mut values)?;
                    if v.ty() != ty {
                        return err("result type mismatch");
                    }
                    Some(v)
                } else {
                    None
                };
                if frames.is_empty() {
                    final_result = result;
                } else if let Some(v) = result {
                    values.push(v);
                }
            }
        }
        Ok(final_result)
    }

    fn push_frame(
        &mut self,
        idx: u32,
        args: Vec<Val>,
        frames: &mut Vec<CallFrame>,
        flat_locals: &mut Vec<Val>,
        label_base: usize,
        value_base: usize,
    ) -> WasmResult<Option<Val>> {
        if let Some((import_idx, type_idx)) = self.imported_func(idx) {
            let ty = self
                .module
                .types
                .get(type_idx as usize)
                .ok_or_else(|| WasmError::new("invalid import type"))?
                .clone();
            let cb = self
                .host_cb
                .ok_or_else(|| WasmError::new("missing host import"))?;
            let abi_args: Vec<KwasmVal> = args.iter().map(|v| v.to_abi()).collect();
            let mut ret = KwasmVal::default();
            let mut has_ret = 0u32;
            // SAFETY: `cb` is the caller-provided host callback ABI. The argument
            // and result pointers are valid for the duration of the call, and
            // `host_ctx` is opaque state owned by the embedder.
            let rc = unsafe {
                cb(
                    self.host_ctx,
                    import_idx as u32,
                    abi_args.as_ptr(),
                    abi_args.len() as u32,
                    &mut ret,
                    &mut has_ret,
                )
            };
            if rc != 0 {
                return err("host import failed");
            }
            if let Some(want) = ty.result {
                if has_ret == 0 {
                    return err("host import missing result");
                }
                let v = Val::from_abi(ret)
                    .ok_or_else(|| WasmError::new("host result type mismatch"))?;
                if v.ty() != want {
                    return err("host result type mismatch");
                }
                return Ok(Some(v));
            }
            if has_ret != 0 {
                return err("host result type mismatch");
            }
            return Ok(None);
        }
        if frames.len() >= MAX_CALL_DEPTH {
            return err("call depth exhausted");
        }
        let imported = self
            .module
            .imports
            .iter()
            .filter(|i| matches!(i.desc, ImportDesc::Func(_)))
            .count();
        let local_idx = idx as usize - imported;
        let (type_idx, func_locals) = {
            let func = self
                .module
                .funcs
                .get(local_idx)
                .ok_or_else(|| WasmError::new("invalid function index"))?;
            (func.type_idx, func.locals.clone())
        };
        let ty = self
            .module
            .types
            .get(type_idx as usize)
            .cloned()
            .ok_or_else(|| WasmError::new("invalid function type"))?;
        if args.len() != ty.params.len() {
            return err("argument count mismatch");
        }
        let locals_base = flat_locals.len();
        flat_locals.extend(args);
        for local in func_locals.iter().copied() {
            flat_locals.push(Val::zero(local));
        }
        frames.push(CallFrame {
            pc: 0,
            local_func_idx: local_idx,
            locals_base,
            value_base,
            label_base,
            result: ty.result,
        });
        Ok(None)
    }
}

fn branch(
    frame: &mut CallFrame,
    labels: &mut Vec<Label>,
    values: &mut Vec<Val>,
    target: BranchTarget,
    depth: usize,
) -> WasmResult<()> {
    if target.is_return {
        let label = Label {
            base: frame.value_base,
            arity: usize::from(frame.result.is_some()),
        };
        normalize_values(values, label)?;
        labels.truncate(frame.label_base);
        frame.pc = usize::MAX;
        return Ok(());
    }
    let active = labels.len() - frame.label_base;
    if depth >= active {
        return err("invalid branch depth");
    }
    let label_index = labels.len() - 1 - depth;
    let mut label = labels[label_index];
    if target.is_loop {
        label.arity = 0;
    }
    normalize_values(values, label)?;
    labels.truncate(label_index + 1);
    frame.pc = target.pc;
    Ok(())
}

fn normalize_values(values: &mut Vec<Val>, label: Label) -> WasmResult<()> {
    if values.len() < label.base + label.arity {
        return err("stack underflow");
    }
    let results = values.split_off(values.len() - label.arity);
    values.truncate(label.base);
    values.extend(results);
    Ok(())
}

fn pop(values: &mut Vec<Val>) -> WasmResult<Val> {
    values
        .pop()
        .ok_or_else(|| WasmError::new("stack underflow"))
}
fn pop_i32(values: &mut Vec<Val>) -> WasmResult<i32> {
    match pop(values)? {
        Val::I32(v) => Ok(v),
        _ => err("type mismatch"),
    }
}
fn pop_i64(values: &mut Vec<Val>) -> WasmResult<i64> {
    match pop(values)? {
        Val::I64(v) => Ok(v),
        _ => err("type mismatch"),
    }
}
fn pop_f32(values: &mut Vec<Val>) -> WasmResult<f32> {
    match pop(values)? {
        Val::F32(v) => Ok(v),
        _ => err("type mismatch"),
    }
}
fn pop_f64(values: &mut Vec<Val>) -> WasmResult<f64> {
    match pop(values)? {
        Val::F64(v) => Ok(v),
        _ => err("type mismatch"),
    }
}
fn pop_args(values: &mut Vec<Val>, params: &[ValType]) -> WasmResult<Vec<Val>> {
    if values.len() < params.len() {
        return err("stack underflow");
    }
    let start = values.len() - params.len();
    let args = values.split_off(start);
    for (want, got) in params.iter().zip(args.iter()) {
        if *want != got.ty() {
            return err("argument type mismatch");
        }
    }
    Ok(args)
}

impl Instance {
    fn addr(&self, base: i32, offset: u32, width: usize) -> WasmResult<usize> {
        if base < 0 {
            return err("memory access out of bounds");
        }
        let addr = base as usize + offset as usize;
        if addr + width > self.memory.len() {
            return err("memory access out of bounds");
        }
        Ok(addr)
    }

    /// Grows linear memory and returns the previous page count or -1.
    pub fn grow_memory(&mut self, delta: u32) -> i32 {
        let old = self.memory.len() / PAGE_SIZE;
        let max = self.mem_max.unwrap_or(MAX_MEM_PAGES).min(MAX_MEM_PAGES) as usize;
        let new = match old.checked_add(delta as usize) {
            Some(v) => v,
            None => return -1,
        };
        if new > max {
            return -1;
        }
        self.memory.resize(new * PAGE_SIZE, 0);
        old as i32
    }

    fn load(&self, op: u8, base: i32, offset: u32) -> WasmResult<Val> {
        let width = match op {
            0x28 => 4,
            0x29 => 8,
            0x2a => 4,
            0x2b => 8,
            0x2c | 0x2d => 1,
            0x2e | 0x2f => 2,
            0x30 | 0x31 => 1,
            0x32 | 0x33 => 2,
            0x34 | 0x35 => 4,
            _ => return err("invalid load opcode"),
        };
        let a = self.addr(base, offset, width)?;
        let b = &self.memory[a..a + width];
        Ok(match op {
            0x28 => Val::I32(i32::from_le_bytes([b[0], b[1], b[2], b[3]])),
            0x29 => {
                let mut x = [0u8; 8];
                x.copy_from_slice(b);
                Val::I64(i64::from_le_bytes(x))
            }
            0x2a => Val::F32(f32::from_le_bytes([b[0], b[1], b[2], b[3]])),
            0x2b => {
                let mut x = [0u8; 8];
                x.copy_from_slice(b);
                Val::F64(f64::from_le_bytes(x))
            }
            0x2c => Val::I32(b[0] as i8 as i32),
            0x2d => Val::I32(b[0] as i32),
            0x2e => Val::I32(i16::from_le_bytes([b[0], b[1]]) as i32),
            0x2f => Val::I32(u16::from_le_bytes([b[0], b[1]]) as i32),
            0x30 => Val::I64(b[0] as i8 as i64),
            0x31 => Val::I64(b[0] as i64),
            0x32 => Val::I64(i16::from_le_bytes([b[0], b[1]]) as i64),
            0x33 => Val::I64(u16::from_le_bytes([b[0], b[1]]) as i64),
            0x34 => Val::I64(i32::from_le_bytes([b[0], b[1], b[2], b[3]]) as i64),
            0x35 => Val::I64(u32::from_le_bytes([b[0], b[1], b[2], b[3]]) as i64),
            _ => unreachable!(),
        })
    }

    fn store(&mut self, op: u8, base: i32, offset: u32, value: Val) -> WasmResult<()> {
        let width = match op {
            0x36 | 0x38 => 4,
            0x37 | 0x39 => 8,
            0x3a | 0x3c => 1,
            0x3b | 0x3d => 2,
            0x3e => 4,
            _ => return err("invalid store opcode"),
        };
        let a = self.addr(base, offset, width)?;
        let bytes: Vec<u8> = match (op, value) {
            (0x36, Val::I32(v)) => v.to_le_bytes().to_vec(),
            (0x37, Val::I64(v)) => v.to_le_bytes().to_vec(),
            (0x38, Val::F32(v)) => v.to_le_bytes().to_vec(),
            (0x39, Val::F64(v)) => v.to_le_bytes().to_vec(),
            (0x3a, Val::I32(v)) => alloc::vec![v as u8],
            (0x3b, Val::I32(v)) => (v as u16).to_le_bytes().to_vec(),
            (0x3c, Val::I64(v)) => alloc::vec![v as u8],
            (0x3d, Val::I64(v)) => (v as u16).to_le_bytes().to_vec(),
            (0x3e, Val::I64(v)) => (v as u32).to_le_bytes().to_vec(),
            _ => return err("store type mismatch"),
        };
        self.memory[a..a + width].copy_from_slice(&bytes[..width]);
        Ok(())
    }
}

fn boolv(x: bool) -> Val {
    Val::I32(if x { 1 } else { 0 })
}

fn div_i32(a: i32, b: i32) -> WasmResult<i32> {
    if b == 0 {
        return err("integer divide by zero");
    }
    if a == i32::MIN && b == -1 {
        return err("integer overflow");
    }
    Ok(a / b)
}
fn div_i64(a: i64, b: i64) -> WasmResult<i64> {
    if b == 0 {
        return err("integer divide by zero");
    }
    if a == i64::MIN && b == -1 {
        return err("integer overflow");
    }
    Ok(a / b)
}

fn trunc_i32(x: f64, signed: bool) -> WasmResult<i32> {
    if x.is_nan() {
        return err("invalid conversion to integer");
    }
    let t = float::trunc64(x);
    if signed {
        if t >= 2147483648.0 || t < -2147483648.0 {
            return err("integer overflow");
        }
        Ok(t as i32)
    } else {
        if t >= 4294967296.0 || t <= -1.0 {
            return err("integer overflow");
        }
        Ok(t as u32 as i32)
    }
}

fn trunc_i64(x: f64, signed: bool) -> WasmResult<i64> {
    if x.is_nan() {
        return err("invalid conversion to integer");
    }
    let t = float::trunc64(x);
    if signed {
        if t >= 9223372036854775808.0 || t < -9223372036854775808.0 {
            return err("integer overflow");
        }
        Ok(t as i64)
    } else {
        if t >= 18446744073709551616.0 || t <= -1.0 {
            return err("integer overflow");
        }
        Ok(t as u64 as i64)
    }
}

fn numeric(op: u8, values: &mut Vec<Val>) -> WasmResult<()> {
    let out = match op {
        0x45 => boolv(pop_i32(values)? == 0),
        0x46..=0x4f => {
            let b = pop_i32(values)?;
            let a = pop_i32(values)?;
            boolv(match op {
                0x46 => a == b,
                0x47 => a != b,
                0x48 => a < b,
                0x49 => (a as u32) < b as u32,
                0x4a => a > b,
                0x4b => (a as u32) > b as u32,
                0x4c => a <= b,
                0x4d => (a as u32) <= b as u32,
                0x4e => a >= b,
                _ => (a as u32) >= b as u32,
            })
        }
        0x50 => boolv(pop_i64(values)? == 0),
        0x51..=0x5a => {
            let b = pop_i64(values)?;
            let a = pop_i64(values)?;
            boolv(match op {
                0x51 => a == b,
                0x52 => a != b,
                0x53 => a < b,
                0x54 => (a as u64) < b as u64,
                0x55 => a > b,
                0x56 => (a as u64) > b as u64,
                0x57 => a <= b,
                0x58 => (a as u64) <= b as u64,
                0x59 => a >= b,
                _ => (a as u64) >= b as u64,
            })
        }
        0x5b..=0x60 => {
            let b = pop_f32(values)?;
            let a = pop_f32(values)?;
            boolv(match op {
                0x5b => a == b,
                0x5c => a != b,
                0x5d => a < b,
                0x5e => a > b,
                0x5f => a <= b,
                _ => a >= b,
            })
        }
        0x61..=0x66 => {
            let b = pop_f64(values)?;
            let a = pop_f64(values)?;
            boolv(match op {
                0x61 => a == b,
                0x62 => a != b,
                0x63 => a < b,
                0x64 => a > b,
                0x65 => a <= b,
                _ => a >= b,
            })
        }
        0x67..=0x78 => {
            if op <= 0x69 {
                let a = pop_i32(values)? as u32;
                Val::I32(match op {
                    0x67 => a.leading_zeros(),
                    0x68 => a.trailing_zeros(),
                    _ => a.count_ones(),
                } as i32)
            } else {
                let b = pop_i32(values)?;
                let a = pop_i32(values)?;
                Val::I32(match op {
                    0x6a => a.wrapping_add(b),
                    0x6b => a.wrapping_sub(b),
                    0x6c => a.wrapping_mul(b),
                    0x6d => div_i32(a, b)?,
                    0x6e => {
                        if b == 0 {
                            return err("integer divide by zero");
                        }
                        ((a as u32) / b as u32) as i32
                    }
                    0x6f => {
                        if b == 0 {
                            return err("integer divide by zero");
                        }
                        a.wrapping_rem(b)
                    }
                    0x70 => {
                        if b == 0 {
                            return err("integer divide by zero");
                        }
                        ((a as u32) % (b as u32)) as i32
                    }
                    0x71 => a & b,
                    0x72 => a | b,
                    0x73 => a ^ b,
                    0x74 => a.wrapping_shl(b as u32),
                    0x75 => a.wrapping_shr(b as u32),
                    0x76 => ((a as u32).wrapping_shr(b as u32)) as i32,
                    0x77 => a.rotate_left((b as u32) & 31),
                    _ => a.rotate_right((b as u32) & 31),
                })
            }
        }
        0x79..=0x8a => {
            if op <= 0x7b {
                let a = pop_i64(values)? as u64;
                Val::I64(match op {
                    0x79 => a.leading_zeros(),
                    0x7a => a.trailing_zeros(),
                    _ => a.count_ones(),
                } as i64)
            } else {
                let b = pop_i64(values)?;
                let a = pop_i64(values)?;
                Val::I64(match op {
                    0x7c => a.wrapping_add(b),
                    0x7d => a.wrapping_sub(b),
                    0x7e => a.wrapping_mul(b),
                    0x7f => div_i64(a, b)?,
                    0x80 => {
                        if b == 0 {
                            return err("integer divide by zero");
                        }
                        ((a as u64) / b as u64) as i64
                    }
                    0x81 => {
                        if b == 0 {
                            return err("integer divide by zero");
                        }
                        a.wrapping_rem(b)
                    }
                    0x82 => {
                        if b == 0 {
                            return err("integer divide by zero");
                        }
                        ((a as u64) % (b as u64)) as i64
                    }
                    0x83 => a & b,
                    0x84 => a | b,
                    0x85 => a ^ b,
                    0x86 => a.wrapping_shl(b as u32),
                    0x87 => a.wrapping_shr(b as u32),
                    0x88 => ((a as u64).wrapping_shr(b as u32)) as i64,
                    0x89 => a.rotate_left((b as u32) & 63),
                    _ => a.rotate_right((b as u32) & 63),
                })
            }
        }
        0x8b..=0x98 => {
            if op <= 0x91 {
                let a = pop_f32(values)?;
                Val::F32(match op {
                    0x8b => a.abs(),
                    0x8c => -a,
                    0x8d => float::ceil32(a),
                    0x8e => float::floor32(a),
                    0x8f => float::trunc32(a),
                    0x90 => float::nearest32(a),
                    _ => float::sqrt32(a),
                })
            } else {
                let b = pop_f32(values)?;
                let a = pop_f32(values)?;
                Val::F32(match op {
                    0x92 => a + b,
                    0x93 => a - b,
                    0x94 => a * b,
                    0x95 => a / b,
                    0x96 => float::min32(a, b),
                    0x97 => float::max32(a, b),
                    _ => float::copysign32(a, b),
                })
            }
        }
        0x99..=0xa6 => {
            if op <= 0x9f {
                let a = pop_f64(values)?;
                Val::F64(match op {
                    0x99 => a.abs(),
                    0x9a => -a,
                    0x9b => float::ceil64(a),
                    0x9c => float::floor64(a),
                    0x9d => float::trunc64(a),
                    0x9e => float::nearest64(a),
                    _ => float::sqrt64(a),
                })
            } else {
                let b = pop_f64(values)?;
                let a = pop_f64(values)?;
                Val::F64(match op {
                    0xa0 => a + b,
                    0xa1 => a - b,
                    0xa2 => a * b,
                    0xa3 => a / b,
                    0xa4 => float::min64(a, b),
                    0xa5 => float::max64(a, b),
                    _ => float::copysign64(a, b),
                })
            }
        }
        0xa7 => Val::I32(pop_i64(values)? as i32),
        0xa8 => Val::I32(trunc_i32(pop_f32(values)? as f64, true)?),
        0xa9 => Val::I32(trunc_i32(pop_f32(values)? as f64, false)?),
        0xaa => Val::I32(trunc_i32(pop_f64(values)?, true)?),
        0xab => Val::I32(trunc_i32(pop_f64(values)?, false)?),
        0xac => Val::I64(trunc_i64(pop_f32(values)? as f64, true)?),
        0xad => Val::I64(trunc_i64(pop_f32(values)? as f64, false)?),
        0xae => Val::I64(trunc_i64(pop_f64(values)?, true)?),
        0xaf => Val::I64(trunc_i64(pop_f64(values)?, false)?),
        0xb0 => Val::F32(pop_i32(values)? as f32),
        0xb1 => Val::F32((pop_i32(values)? as u32) as f32),
        0xb2 => Val::F32(pop_i64(values)? as f32),
        0xb3 => Val::F32((pop_i64(values)? as u64) as f32),
        0xb4 => Val::F32(pop_f64(values)? as f32),
        0xb5 => Val::F64(pop_i32(values)? as f64),
        0xb6 => Val::F64((pop_i32(values)? as u32) as f64),
        0xb7 => Val::F64(pop_i64(values)? as f64),
        0xb8 => Val::F64((pop_i64(values)? as u64) as f64),
        0xb9 => Val::F64(pop_f32(values)? as f64),
        0xba => Val::I32(pop_f32(values)?.to_bits() as i32),
        0xbb => Val::I64(pop_f64(values)?.to_bits() as i64),
        0xbc => Val::F32(f32::from_bits(pop_i32(values)? as u32)),
        0xbd => Val::F64(f64::from_bits(pop_i64(values)? as u64)),
        0xc0 => Val::I32(pop_i32(values)? as i8 as i32),
        0xc1 => Val::I32(pop_i32(values)? as i16 as i32),
        0xc2 => Val::I64(pop_i64(values)? as i8 as i64),
        0xc3 => Val::I64(pop_i64(values)? as i16 as i64),
        0xc4 => Val::I64(pop_i64(values)? as i32 as i64),
        _ => return err("unknown numeric opcode"),
    };
    values.push(out);
    Ok(())
}
