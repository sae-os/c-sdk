//! Write the same declarations as Rust, for the SaeOS module of the `libc`
//! crate. The C headers and these bindings have one source.

use quote::ToTokens;
use saeos_c_api_core::{CapiAttr, find_c_api_attr, map_named_type};
use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write;
use std::path::PathBuf;
use syn::{
    BareFnArg, Expr, Fields, FnArg, GenericArgument, ImplItem, Item, Lit, PathArguments,
    ReturnType, Type, Visibility,
};

/// Types that the `libc` crate has under the same name everywhere.
const KNOWN: &[&str] = &[
    "c_void",
    "c_char",
    "c_schar",
    "c_uchar",
    "c_short",
    "c_ushort",
    "c_int",
    "c_uint",
    "c_long",
    "c_ulong",
    "c_longlong",
    "c_ulonglong",
    "c_float",
    "c_double",
    "usize",
    "isize",
    "f32",
    "f64",
    "i8",
    "u8",
    "i16",
    "u16",
    "i32",
    "u32",
    "i64",
    "u64",
    "intmax_t",
    "uintmax_t",
];

struct Names {
    /// The name in C of each tagged Rust type.
    types: BTreeMap<String, String>,
}

/// `None` for what Rust callers cannot use, such as `va_list`.
type Rendered = Option<String>;

impl Names {
    fn ty(&self, ty: &Type) -> Rendered {
        Some(match ty {
            Type::Ptr(pointer) => {
                let kind = if pointer.const_token.is_some() {
                    "const"
                } else {
                    "mut"
                };
                format!("*{kind} {}", self.ty(&pointer.elem)?)
            }
            Type::Array(array) => {
                format!("[{}; {}]", self.ty(&array.elem)?, self.value(&array.len)?)
            }
            Type::BareFn(function) => {
                let mut inputs = Vec::new();
                for BareFnArg { ty, .. } in &function.inputs {
                    inputs.push(self.ty(ty)?);
                }
                let output = self.output(&function.output)?;
                format!("unsafe extern \"C\" fn({}){output}", inputs.join(", "))
            }
            Type::Path(path) => {
                let last = path.path.segments.last()?;
                let name = last.ident.to_string();
                if name == "Option"
                    && let PathArguments::AngleBracketed(arguments) = &last.arguments
                    && let Some(GenericArgument::Type(inner)) = arguments.args.first()
                {
                    return Some(format!("Option<{}>", self.ty(inner)?));
                }
                if KNOWN.contains(&name.as_str()) {
                    name
                } else if let Some(name) = self.types.get(&name) {
                    name.clone()
                } else if name == "VaList" {
                    return None;
                } else {
                    // A struct that only the C templates have.
                    let c_name = map_named_type(&name)?;
                    c_name.strip_prefix("struct ").unwrap_or(c_name).into()
                }
            }
            Type::Tuple(tuple) if tuple.elems.is_empty() => "()".into(),
            Type::Never(_) => "!".into(),
            Type::Paren(inner) => self.ty(&inner.elem)?,
            Type::Group(inner) => self.ty(&inner.elem)?,
            _ => return None,
        })
    }

    fn output(&self, output: &ReturnType) -> Rendered {
        Some(match output {
            ReturnType::Default => String::new(),
            ReturnType::Type(_, ty) => format!(" -> {}", self.ty(ty)?),
        })
    }

    /// A constant without the newtypes, paths and casts around it.
    fn value(&self, expr: &Expr) -> Rendered {
        match expr {
            Expr::Cast(cast) => self.value(&cast.expr),
            Expr::Group(group) => self.value(&group.expr),
            Expr::Paren(paren) => self.value(&paren.expr),
            Expr::Call(call) => self.value(call.args.first()?),
            Expr::Path(path) => Some(path.path.segments.last()?.ident.to_string()),
            Expr::Lit(literal) => Some(match &literal.lit {
                Lit::Int(number) => {
                    let token = number.to_string();
                    let digits = token.strip_suffix(number.suffix()).unwrap_or(&token);
                    // Bits above the sign keep their place in an int, as in C.
                    match number.base10_parse::<u64>().ok()? {
                        0x8000_0000..=0xffff_ffff => format!("{digits}_u32 as _"),
                        _ => digits.into(),
                    }
                }
                other => other.to_token_stream().to_string(),
            }),
            Expr::Unary(unary) => Some(format!(
                "{}{}",
                unary.op.to_token_stream(),
                self.value(&unary.expr)?
            )),
            _ => None,
        }
    }
}

fn walk<'a>(items: &'a [Item], out: &mut Vec<(CapiAttr, &'a Item)>) -> Result<(), String> {
    for item in items {
        if let Item::Mod(module) = item {
            if let Some((_, inner)) = &module.content {
                walk(inner, out)?;
            }
        } else if let Some(attr) =
            find_c_api_attr(super::item_attrs(item)).map_err(|e| e.to_string())?
        {
            out.push((attr, item));
        }
    }
    Ok(())
}

/// The `#define`s of the C templates whose value is one plain number.
fn template_constants(out: &mut BTreeMap<String, String>) {
    for header in saeos_c_api_core::ALLOWED_HEADERS {
        let template = super::templates::template_for(header);
        for text in [
            template.pre_decls,
            template.mid_macros,
            template.post_macros,
        ] {
            for line in text.lines() {
                let Some((name, value)) = line
                    .trim()
                    .strip_prefix("#define ")
                    .and_then(|rest| rest.split_once(' '))
                else {
                    continue;
                };
                // A macro with arguments keeps its bracket in the name.
                if name.contains('(') {
                    continue;
                }
                if let Some(value) = number(value.trim()) {
                    out.insert(name.into(), value);
                }
            }
        }
    }
}

/// `(1U << 31)`, `0x80045430U`, `02000000`, `EPOLLIN`-like names excluded.
fn number(text: &str) -> Option<String> {
    let text = text.trim_start_matches('(').trim_end_matches(')');
    let value = if let Some((left, right)) = text.split_once("<<") {
        digits(left)?.checked_shl(digits(right)? as u32)?
    } else {
        digits(text)?
    };
    // Bits above the sign keep their place in an int, as in C.
    Some(if let Ok(value) = i32::try_from(value) {
        format!("c_int = {value:#x}")
    } else if let Ok(value) = u32::try_from(value) {
        format!("c_int = {value:#x}_u32 as c_int")
    } else {
        format!("c_ulong = {value:#x}")
    })
}

fn digits(text: &str) -> Option<u64> {
    let text = text.trim().trim_end_matches(['U', 'L', 'u', 'l']);
    if let Some(hex) = text.strip_prefix("0x") {
        u64::from_str_radix(hex, 16).ok()
    } else if text.len() > 1 && text.starts_with('0') {
        u64::from_str_radix(text, 8).ok()
    } else {
        text.parse().ok()
    }
}

/// The type that the `libc` crate gives a constant on Linux, where it is not the
/// one of our C library. A `#define` has none, so C programs cannot tell.
fn usual_type(name: &str) -> Option<&'static str> {
    if name.starts_with("SYS_") {
        Some("c_long")
    } else if name.starts_with("POLL") {
        Some("c_short")
    } else if ["TIOC", "FIO", "SNDCTL_"]
        .iter()
        .any(|start| name.starts_with(start))
    {
        Some("c_ulong")
    } else if name == "PTHREAD_STACK_MIN" {
        Some("size_t")
    } else {
        None
    }
}

pub fn render(files: &[PathBuf], skip: &BTreeSet<String>) -> Result<String, String> {
    let mut sources = Vec::new();
    for path in files {
        let text = std::fs::read_to_string(path).map_err(|e| format!("{}: {e}", path.display()))?;
        sources.push(syn::parse_file(&text).map_err(|e| format!("{}: {e}", path.display()))?);
    }
    let mut items = Vec::new();
    for source in &sources {
        walk(&source.items, &mut items)?;
    }

    let mut names = Names {
        types: BTreeMap::new(),
    };
    for (attr, item) in &items {
        let ident = match item {
            Item::Struct(item) => item.ident.to_string(),
            Item::Type(item) => item.ident.to_string(),
            _ => continue,
        };
        let name = attr.name.clone().unwrap_or_else(|| ident.clone());
        names.types.insert(ident, name);
    }

    let mut types = String::new();
    let mut structs = String::new();
    let mut constants = BTreeMap::new();
    let mut functions = String::new();
    template_constants(&mut constants);
    for (attr, item) in &items {
        match item {
            Item::Type(item) => {
                let name = &names.types[&item.ident.to_string()];
                if let (false, Some(ty)) = (skip.contains(name), names.ty(&item.ty)) {
                    let _ = writeln!(types, "pub type {name} = {ty};");
                }
            }
            Item::Struct(item) => {
                let name = &names.types[&item.ident.to_string()];
                if skip.contains(name) {
                    continue;
                }
                if attr.opaque {
                    let _ = writeln!(types, "extern_ty! {{ pub type {name}; }}");
                    continue;
                }
                let Fields::Named(fields) = &item.fields else {
                    continue;
                };
                let mut body = String::new();
                for field in &fields.named {
                    let ty = names
                        .ty(&field.ty)
                        .ok_or_else(|| format!("{name}: a field has no type in Rust"))?;
                    let field = field.ident.as_ref().expect("named field");
                    let _ = writeln!(body, "pub {field}: {ty},");
                }
                let _ = writeln!(structs, "pub struct {name} {{\n{body}}}");
            }
            Item::Const(item) => {
                let name = attr.name.clone().unwrap_or_else(|| item.ident.to_string());
                if let (Some(ty), Some(value)) = (names.ty(&item.ty), names.value(&item.expr)) {
                    constants.insert(name, format!("{ty} = {value}"));
                }
            }
            Item::Impl(item) => {
                for item in &item.items {
                    if let ImplItem::Const(item) = item
                        && matches!(item.vis, Visibility::Public(_))
                        && let Some(value) = names.value(&item.expr)
                    {
                        constants.insert(item.ident.to_string(), format!("c_int = {value}"));
                    }
                }
            }
            Item::Static(item) => {
                let name = attr.name.clone().unwrap_or_else(|| item.ident.to_string());
                if let (false, Some(ty)) = (skip.contains(&name), names.ty(&item.ty)) {
                    let _ = writeln!(functions, "pub static mut {name}: {ty};");
                }
            }
            Item::Fn(item) => {
                let name = attr
                    .name
                    .clone()
                    .unwrap_or_else(|| item.sig.ident.to_string());
                let mut inputs = Some(Vec::new());
                for (index, input) in item.sig.inputs.iter().enumerate() {
                    let ty = match input {
                        FnArg::Typed(input) => names.ty(&input.ty),
                        FnArg::Receiver(_) => None,
                    };
                    inputs = inputs.zip(ty).map(|(mut inputs, ty)| {
                        inputs.push(format!("arg{}: {ty}", index + 1));
                        inputs
                    });
                }
                if let (false, Some(mut inputs), Some(output)) =
                    (skip.contains(&name), inputs, names.output(&item.sig.output))
                {
                    if item.sig.variadic.is_some() {
                        inputs.push("...".into());
                    }
                    let _ = writeln!(functions, "pub fn {name}({}){output};", inputs.join(", "));
                }
            }
            _ => {}
        }
    }
    let mut out =
        String::from("// Generated by mkheaders from the C library of SaeOS. Do not edit.\n\n");
    out.push_str(&types);
    let _ = writeln!(out, "\ns! {{\n{structs}}}\n");
    for (name, value) in &constants {
        if !skip.contains(name) {
            let _ = match usual_type(name) {
                Some(ty) => {
                    let value = value.split_once(" = ").map_or("", |(_, value)| value);
                    let value = value.split("_u32").next().unwrap_or(value);
                    writeln!(out, "pub const {name}: {ty} = {value};")
                }
                None => writeln!(out, "pub const {name}: {value};"),
            };
        }
    }
    let _ = writeln!(out, "\nextern \"C\" {{\n{functions}}}");
    Ok(out)
}
