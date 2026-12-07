//! Core types for the Kestrel WebAssembly engine.

use alloc::string::String;
use alloc::vec::Vec;

pub const MAX_BYTES: usize = 2 * 1024 * 1024;
pub const MAX_TYPES: usize = 256;
pub const MAX_FUNCS: usize = 512;
pub const MAX_LOCALS: usize = 256;
pub const MAX_MEM_PAGES: u32 = 64;
pub const MAX_TABLE_ELEMS: usize = 1024;
pub const MAX_STACK: usize = 2048;
pub const MAX_CALL_DEPTH: usize = 64;
pub const MAX_LABELS: usize = 256;
pub const PAGE_SIZE: usize = 65536;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum ValType {
    I32,
    I64,
    F32,
    F64,
}

impl ValType {
    pub fn abi(self) -> u32 {
        match self {
            Self::I32 => 1,
            Self::I64 => 2,
            Self::F32 => 3,
            Self::F64 => 4,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Val {
    I32(i32),
    I64(i64),
    F32(f32),
    F64(f64),
}

impl Val {
    pub fn ty(self) -> ValType {
        match self {
            Self::I32(_) => ValType::I32,
            Self::I64(_) => ValType::I64,
            Self::F32(_) => ValType::F32,
            Self::F64(_) => ValType::F64,
        }
    }
    pub fn zero(ty: ValType) -> Self {
        match ty {
            ValType::I32 => Self::I32(0),
            ValType::I64 => Self::I64(0),
            ValType::F32 => Self::F32(0.0),
            ValType::F64 => Self::F64(0.0),
        }
    }
    pub fn to_abi(self) -> KwasmVal {
        let (kind, bits) = match self {
            Self::I32(v) => (1, v as u32 as u64),
            Self::I64(v) => (2, v as u64),
            Self::F32(v) => (3, v.to_bits() as u64),
            Self::F64(v) => (4, v.to_bits()),
        };
        KwasmVal { kind, pad: 0, bits }
    }
    pub fn from_abi(v: KwasmVal) -> Option<Self> {
        match v.kind {
            1 => Some(Self::I32(v.bits as u32 as i32)),
            2 => Some(Self::I64(v.bits as i64)),
            3 => Some(Self::F32(f32::from_bits(v.bits as u32))),
            4 => Some(Self::F64(f64::from_bits(v.bits))),
            _ => None,
        }
    }
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct KwasmVal {
    pub kind: u32,
    pub pad: u32,
    pub bits: u64,
}

const _: () = assert!(core::mem::size_of::<KwasmVal>() == 16);

pub type KwasmHostCall = unsafe extern "C" fn(
    *mut core::ffi::c_void,
    u32,
    *const KwasmVal,
    u32,
    *mut KwasmVal,
    *mut u32,
) -> i32;

#[derive(Clone, Debug, Default, Eq, PartialEq)]
pub struct FuncType {
    pub params: Vec<ValType>,
    pub result: Option<ValType>,
}

#[derive(Clone, Copy, Debug)]
pub struct Limits {
    pub min: u32,
    pub max: Option<u32>,
}

#[derive(Clone, Copy, Debug)]
pub struct GlobalType {
    pub ty: ValType,
    pub mutable: bool,
}

#[derive(Clone, Debug)]
pub enum ImportDesc {
    Func(u32),
    Table(Limits),
    Memory(Limits),
    Global(GlobalType),
}

impl ImportDesc {
    pub fn kind(&self) -> u32 {
        match self {
            Self::Func(_) => 0,
            Self::Table(_) => 1,
            Self::Memory(_) => 2,
            Self::Global(_) => 3,
        }
    }
}

#[derive(Clone, Copy, Debug)]
pub enum ExportKind {
    Func,
    Table,
    Memory,
    Global,
}

impl ExportKind {
    pub fn abi(self) -> u32 {
        match self {
            Self::Func => 0,
            Self::Table => 1,
            Self::Memory => 2,
            Self::Global => 3,
        }
    }
}

#[derive(Clone, Debug)]
pub struct Import {
    pub module: String,
    pub name: String,
    pub desc: ImportDesc,
}

#[derive(Clone, Copy, Debug)]
pub struct Export {
    pub name_index: usize,
    pub kind: ExportKind,
    pub index: u32,
}

#[derive(Clone, Debug)]
pub struct ExportName {
    pub name: String,
    pub kind: ExportKind,
    pub index: u32,
}

#[derive(Clone, Debug)]
pub struct GlobalDef {
    pub ty: GlobalType,
    pub init: InitExpr,
}

#[derive(Clone, Copy, Debug)]
pub enum InitExpr {
    Const(Val),
    Global(u32),
}

#[derive(Clone, Debug)]
pub struct Elem {
    pub offset: InitExpr,
    pub funcs: Vec<u32>,
}

#[derive(Clone, Debug)]
pub struct Data {
    pub offset: InitExpr,
    pub bytes: Vec<u8>,
}

#[derive(Clone, Debug)]
pub enum Op {
    Unreachable,
    Nop,
    Block {
        end: usize,
        arity: usize,
    },
    Loop {
        end: usize,
        arity: usize,
    },
    If {
        else_pc: Option<usize>,
        end: usize,
        arity: usize,
    },
    Else {
        end: usize,
    },
    End,
    Br {
        target: BranchTarget,
        depth: usize,
    },
    BrIf {
        target: BranchTarget,
        depth: usize,
    },
    BrTable {
        targets: Vec<BranchTarget>,
        depths: Vec<usize>,
        default: BranchTarget,
        default_depth: usize,
    },
    Return,
    Call(u32),
    CallIndirect(u32),
    Drop,
    Select,
    LocalGet(u32),
    LocalSet(u32),
    LocalTee(u32),
    GlobalGet(u32),
    GlobalSet(u32),
    Load {
        op: u8,
        offset: u32,
    },
    Store {
        op: u8,
        offset: u32,
    },
    MemorySize,
    MemoryGrow,
    I32Const(i32),
    I64Const(i64),
    F32Const(f32),
    F64Const(f64),
    Numeric(u8),
}

#[derive(Clone, Copy, Debug)]
pub struct BranchTarget {
    pub pc: usize,
    pub is_loop: bool,
    pub is_return: bool,
}

#[derive(Clone, Debug)]
pub struct Function {
    pub type_idx: u32,
    pub locals: Vec<ValType>,
    pub ops: Vec<Op>,
}

#[derive(Clone, Debug, Default)]
pub struct Module {
    pub types: Vec<FuncType>,
    pub imports: Vec<Import>,
    pub funcs: Vec<Function>,
    pub table: Option<Limits>,
    pub memory: Option<Limits>,
    pub globals: Vec<GlobalDef>,
    pub exports: Vec<ExportName>,
    pub start: Option<u32>,
    pub elems: Vec<Elem>,
    pub datas: Vec<Data>,
}

#[derive(Clone, Debug)]
pub struct WasmError(pub String);

impl WasmError {
    pub fn new(msg: &str) -> Self {
        Self(String::from(msg))
    }
}

impl core::fmt::Display for WasmError {
    fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        f.write_str(&self.0)
    }
}

pub type WasmResult<T> = Result<T, WasmError>;
