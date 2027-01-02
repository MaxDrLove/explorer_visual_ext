#include "syntax.h"
#include <algorithm>
#include <string>

#undef pascal // windef.h defines it as a calling convention

namespace eve::syntax {
enum class Flavor : uint8_t {
    plain, code, yaml, ini, markdown, markup, css, diff, subtitle, batch, org, rst, adoc, latex, bibtex, rdp, reg, prose
};
struct Grammar {
    Flavor flavor = Flavor::code;
    View keywords, types, literals;
    View comment1, comment2, blockOpen, blockClose;
    View quotes = L"\"'";
    View triple;
    View heading = L"#";
    // `open|close` pairs of strings that may span lines, attribute brackets, and a prefix that makes a line a string.
    View multi, attrOpen, attrClose, lineStr;
    bool fold = false, pascal = false, dollar = false, at = false, preproc = false, colonKeys = false,
         backslash = false, bang = false, hyphen = false, cmdlets = false, assign = false, targets = false,
         spaced = false, hash = false;
    bool nested = false, escape = false, launch = false, symbols = false, directive = false, sfc = false, mdx = false,
         chars = false;   // chars: a backslash outside a string starts a character literal (`\"`, `\newline`)
    uint8_t heredoc = 0;  // 1: <<EOF   2: <<<EOT
    uint8_t assembly = 0; // 1: GNU as   2: NASM/MASM
};
namespace {
constexpr auto npos = View::npos;
bool space(wchar_t c) { return c == L' ' || c == L'\t' || c == L'\r' || c == L'\n' || c == 0xa0; }
bool digit(wchar_t c) { return c >= L'0' && c <= L'9'; }
bool alpha(wchar_t c) { return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || c >= 0x80; }
bool ident(wchar_t c) { return alpha(c) || digit(c) || c == L'_'; }
bool upper(wchar_t c) { return c >= L'A' && c <= L'Z'; }
bool lower(wchar_t c) { return c >= L'a' && c <= L'z'; }
wchar_t lowered(wchar_t c) { return upper(c) ? static_cast<wchar_t>(c + 32) : c; }
bool same(View a, View b, bool fold) {
    return a.size() == b.size() && (fold ? std::ranges::equal(a, b, std::ranges::equal_to{}, lowered, lowered) : a == b);
}
// Word lists are space separated; the handful of words per line keeps a linear scan cheap.
bool has(View list, View word, bool fold) {
    for (size_t i = 0; i < list.size();) {
        if (list[i] == L' ') { ++i; continue; }
        const auto end = std::min(list.find(L' ', i), list.size());
        if (same(list.substr(i, end - i), word, fold)) return true;
        i = end;
    }
    return false;
}
void emit(std::vector<Span>& out, size_t from, size_t to, Kind kind) {
    if (to > from && kind != Kind::plain)
        out.push_back({static_cast<uint32_t>(from), static_cast<uint32_t>(to - from), kind});
}
size_t skip(View s, size_t i) {
    while (i < s.size() && space(s[i])) ++i;
    return i;
}
// Length of the list word that `rest` starts with (0 when none does).
size_t wordAt(View list, View rest) {
    for (size_t i = 0; i < list.size();) {
        if (list[i] == L' ') { ++i; continue; }
        const auto end = std::min(list.find(L' ', i), list.size());
        if (rest.starts_with(list.substr(i, end - i))) return end - i;
        i = end;
    }
    return 0;
}
struct Pair {
    size_t open = 0;
    View close;
};
Pair pairAt(View list, View rest) {
    for (size_t i = 0; i < list.size();) {
        if (list[i] == L' ') { ++i; continue; }
        const auto end = std::min(list.find(L' ', i), list.size());
        const View item = list.substr(i, end - i);
        if (const auto bar = item.find(L'|'); bar != npos && bar > 0 && rest.starts_with(item.substr(0, bar)))
            return {bar, item.substr(bar + 1)};
        i = end;
    }
    return {};
}
bool ruler(View s, wchar_t c, size_t least) {
    while (!s.empty() && s.back() == L' ') s.remove_suffix(1);
    return s.size() >= least && std::ranges::all_of(s, [c](wchar_t x) { return x == c; });
}

constexpr View typeIntro = L"class struct enum interface trait namespace record object protocol module impl extension "
    L"union typedef actor new type data newtype instance message model datasource generator view defmodule "
    L"defprotocol defimpl defrecord service";
constexpr View functionIntro = L"def fn func function fun proc sub defn defp macro defmacro defmulti defmethod rpc "
    L"method iterator converter template";
constexpr View psOperators = L"eq ne gt ge lt le like notlike match notmatch contains notcontains in notin replace "
    L"split join and or not xor is isnot as band bor bxor bnot shl shr f ieq ine igt ilt ceq cne cgt clt cle cge "
    L"ilike imatch creplace isplit csplit";
constexpr View asmPseudo = L"db dw dd dq dt resb resw resd resq equ times proc endp segment ends struc endstruc "
    L"macro endm";
constexpr View asmPrefix = L"rep repe repne repz repnz lock";
constexpr View asmSizes = L"byte word dword qword tbyte xmmword ymmword zmmword ptr offset short near far";

// x86, ARM, AArch64 and RISC-V register names.
bool registerName(View w) {
    static constexpr View fixed = L"rax rbx rcx rdx rsi rdi rsp rbp rip eax ebx ecx edx esi edi esp ebp eip ax bx cx "
        L"dx si di sp bp ip al bl cl dl ah bh ch dh sil dil spl bpl cs ds es fs gs ss lr fp pc xzr wzr wsp cpsr "
        L"spsr zero ra gp tp eflags rflags";
    if (w.empty() || w.size() > 5) return false;
    wchar_t low[8]{};
    for (size_t i = 0; i < w.size(); ++i) low[i] = lowered(w[i]);
    const View name(low, w.size());
    if (has(fixed, name, false)) return true;
    size_t p = 0;
    while (p < name.size() && lower(name[p])) ++p;
    if (p == 0 || p == name.size() || p > 3) return false;
    const auto prefix = name.substr(0, p);
    size_t q = p;
    while (q < name.size() && digit(name[q])) ++q;
    if (q - p == 0 || q - p > 2) return false;
    const auto suffix = name.substr(q);
    if (!suffix.empty() && !(prefix == L"r" && p == 1 && suffix.size() == 1 && View(L"dwb").contains(suffix[0]))) return false;
    return has(L"r x w v b h s d q xmm ymm zmm mm st k a t f p c cr dr", prefix, false);
}

constexpr View cWords = L"auto break case const continue default do else enum extern for goto if inline register "
    L"restrict return sizeof static struct switch typedef union volatile while";
constexpr View cTypes = L"int char short long float double void signed unsigned bool size_t ssize_t ptrdiff_t "
    L"intptr_t uintptr_t int8_t int16_t int32_t int64_t uint8_t uint16_t uint32_t uint64_t wchar_t FILE";
constexpr View cppWords = L"alignas alignof and asm catch class concept consteval constexpr constinit const_cast "
    L"co_await co_return co_yield decltype delete dynamic_cast explicit export final friend mutable namespace new "
    L"noexcept not operator or override private protected public reinterpret_cast requires static_assert "
    L"static_cast template this thread_local throw try typeid typename using virtual "
    L"auto break case const continue default do else enum extern for goto if inline register return sizeof static "
    L"struct switch typedef union volatile while";
constexpr View cppTypes = L"int char short long float double void signed unsigned bool size_t wchar_t char8_t "
    L"char16_t char32_t int8_t int16_t int32_t int64_t uint8_t uint16_t uint32_t uint64_t string string_view vector "
    L"map set unordered_map array span optional variant expected unique_ptr shared_ptr";
constexpr View jsWords = L"async await break case catch class const continue debugger default delete do else enum "
    L"export extends finally for function if import in instanceof let new of return static super switch this throw "
    L"try typeof var void while with yield from as get set implements interface package private protected public "
    L"abstract declare namespace type readonly keyof infer is satisfies override module require";
constexpr View jsTypes = L"any boolean never number object string symbol unknown bigint Array Map Set Promise Record "
    L"Partial";

Grammar cLike(View words, View types, View literals) {
    Grammar g;
    g.keywords = words;
    g.types = types;
    g.literals = literals;
    g.comment1 = L"//";
    g.blockOpen = L"/*";
    g.blockClose = L"*/";
    return g;
}
Grammar hashLike(View words, View types, View literals) {
    Grammar g;
    g.keywords = words;
    g.types = types;
    g.literals = literals;
    g.comment1 = L"#";
    return g;
}
Grammar flavored(Flavor flavor) {
    Grammar g;
    g.flavor = flavor;
    return g;
}

struct Entry {
    View extensions;
    Grammar grammar;
};
const std::vector<Entry>& table() {
    static const std::vector<Entry> entries = [] {
        std::vector<Entry> v;
        auto add = [&](View extensions, Grammar g) { v.push_back({extensions, std::move(g)}); };
        {
            auto g = cLike(cWords, cTypes, L"NULL true false");
            g.preproc = true;
            add(L" .c ", g);
            g = cLike(cppWords, cppTypes, L"nullptr NULL true false");
            g.preproc = true;
            g.attrOpen = L"[[";
            g.attrClose = L"]]";
            add(L" .h .hh .hpp .hxx .inl .ipp .cc .cpp .cxx .ino .c++ .h++ .cppm .ixx .tpp .tcc .txx .rc .rc2 .idl .odl .mof "
                L".scad ", g);
            g.keywords = L"__global__ __device__ __host__ __shared__ __constant__ __managed__ __restrict__ __forceinline__ "
                L"__noinline__ __launch_bounds__ __syncthreads __threadfence __shfl_sync __ldg "
                L"alignas alignof and asm catch class concept consteval constexpr constinit const_cast co_await "
                L"co_return co_yield decltype delete dynamic_cast explicit export final friend mutable namespace new "
                L"noexcept not operator or override private protected public reinterpret_cast requires static_assert "
                L"static_cast template this thread_local throw try typeid typename using virtual auto break case const "
                L"continue default do else enum extern for goto if inline register return sizeof static struct switch "
                L"typedef union volatile while";
            g.types = L"int char short long float double void signed unsigned bool size_t half dim3 cudaError_t "
                L"cudaStream_t cudaEvent_t float2 float3 float4 int2 int3 int4 uint2 uint3 uint4 uchar4 double2 "
                L"double3 double4 threadIdx blockIdx blockDim gridDim warpSize __half __nv_bfloat16 "
                L"int8_t int16_t int32_t int64_t uint8_t uint16_t uint32_t uint64_t";
            g.launch = true;
            add(L" .cu .cuh ", g);
            g.keywords = L"kernel vertex fragment compute device constant threadgroup thread constexpr static inline "
                L"using namespace struct class enum template typename if else for while do switch case default break "
                L"continue return discard_fragment typedef const volatile";
            g.types = L"half half2 half3 half4 float2 float3 float4 float2x2 float3x3 float4x4 int2 int3 int4 uint uint2 "
                L"uint3 uint4 short2 short3 short4 ushort uchar char2 char3 char4 bool2 bool3 bool4 texture1d texture2d "
                L"texture3d texturecube depth2d sampler array simdgroup_float8x8 atomic_int atomic_uint size_t "
                L"int char short long float double void bool uint8_t uint16_t uint32_t uint64_t int8_t int16_t int32_t "
                L"int64_t";
            g.launch = false;
            add(L" .metal ", g);
        }
        {
            auto g = cLike(L"abstract as base break case catch checked class const continue default delegate do else "
                L"enum event explicit extern finally fixed for foreach goto if implicit in interface internal is lock "
                L"namespace new operator out override params private protected public readonly ref return sealed "
                L"sizeof stackalloc static struct switch this throw try typeof unchecked unsafe using virtual volatile "
                L"while var async await record init get set yield where when with required file global partial nameof",
                L"bool byte char decimal double float int long object sbyte short string uint ulong ushort void dynamic",
                L"true false null");
            g.pascal = g.preproc = true;
            g.triple = L"\"";
            add(L" .cs .csx .cake .vala .vapi ", g);
        }
        {
            auto g = cLike(L"abstract assert break case catch class const continue default do else enum extends final "
                L"finally for goto if implements import instanceof interface native new package private protected "
                L"public return static strictfp super switch synchronized this throw throws transient try volatile "
                L"while var record sealed permits yield",
                L"boolean byte char double float int long short void String Object", L"true false null");
            g.pascal = g.at = true;
            g.triple = L"\"";
            add(L" .java ", g);
            g.keywords = L"as assert break case catch class continue def default do else enum extends finally for "
                L"goto if implements import in instanceof interface new package return super switch this throw "
                L"throws trait try while";
            g.triple = L"\"'";
            add(L" .groovy .gvy .gsh ", g);
            g.keywords = L"as assert break case catch class continue def default do else enum extends finally for "
                L"goto if implements import in instanceof interface new package return super switch this throw "
                L"throws trait try while plugins id apply plugin dependencies repositories allprojects subprojects "
                L"buildscript ext task tasks sourceSets android implementation api compileOnly runtimeOnly "
                L"testImplementation testRuntimeOnly annotationProcessor classpath project group version "
                L"sourceCompatibility targetCompatibility mavenCentral google gradlePluginPortal maven "
                L"url pluginManagement rootProject include";
            add(L" .gradle ", g);
        }
        {
            auto g = cLike(L"as break class continue do else for fun if in interface is object package return super "
                L"this throw try typealias typeof val var when while by catch constructor delegate dynamic file "
                L"finally get import init set value where abstract annotation companion const crossinline data enum "
                L"expect external final infix inline inner internal lateinit noinline open operator out override "
                L"private protected public reified sealed suspend tailrec vararg",
                L"Int Long Short Byte Float Double Boolean Char String Unit Any Nothing", L"true false null");
            g.pascal = g.at = g.nested = true;
            g.triple = L"\"";
            add(L" .kt .kts ", g);
            g.keywords = L"associatedtype class deinit enum extension fileprivate func import init inout internal let "
                L"open operator private protocol public rethrows static struct subscript typealias var break case "
                L"catch continue default defer do else fallthrough for guard if in repeat return throw switch where "
                L"while as await async is self Self super throws try";
            g.types = L"Int Int8 Int16 Int32 Int64 UInt UInt8 Double Float Bool String Character Array Dictionary Set "
                L"Optional Void Any";
            g.literals = L"true false nil";
            add(L" .swift ", g);
            g.keywords = L"abstract case catch class def do else extends final finally for forSome if implicit "
                L"import lazy match new object override package private protected return sealed super this throw "
                L"trait try type val var while with yield given using enum then export opaque";
            g.types = L"Int Long Double Float Boolean String Unit Any AnyRef Nothing Option List Map Seq";
            g.literals = L"true false null";
            add(L" .scala .sbt ", g);
            g.keywords = L"abstract as assert async await break case catch class const continue covariant default "
                L"deferred do dynamic else enum export extends extension external factory final finally for get "
                L"hide if implements import in interface is late library mixin new on operator part required "
                L"rethrow return set show static super switch sync this throw try typedef var void while with yield";
            g.types = L"int double num String bool List Map Set Object Future Stream Function";
            add(L" .dart ", g);
        }
        {
            auto g = cLike(L"break case chan const continue default defer else fallthrough for func go goto if "
                L"import interface map package range return select struct switch type var",
                L"bool byte complex64 complex128 error float32 float64 int int8 int16 int32 int64 rune string uint "
                L"uint8 uint16 uint32 uint64 uintptr any comparable", L"true false nil iota");
            g.pascal = true;
            g.quotes = L"\"'";
            g.multi = L"`|`";
            add(L" .go ", g);
        }
        {
            auto g = cLike(L"as async await break const continue crate dyn else enum extern fn for if impl in let "
                L"loop match mod move mut pub ref return self Self static struct super trait type unsafe use where "
                L"while abstract become box do final macro override priv try typeof unsized virtual yield",
                L"bool char f32 f64 i8 i16 i32 i64 i128 isize str u8 u16 u32 u64 u128 usize String Vec Option Result "
                L"Box Rc Arc", L"true false None Some Ok Err");
            g.pascal = g.bang = g.nested = true;
            g.quotes = L"\"";
            g.attrOpen = L"#[ #![";
            g.attrClose = L"]";
            add(L" .rs ", g);
        }
        {
            auto g = cLike(jsWords, jsTypes, L"true false null undefined NaN Infinity");
            g.pascal = g.at = true;
            g.quotes = L"\"'";
            g.multi = L"`|`";
            g.escape = true;
            add(L" .js .jsx .mjs .cjs .ts .tsx .mts .cts .es6 .gs .qml ", g);
        }
        {
            auto g = cLike(L"", L"", L"true false null");
            g.quotes = L"\"'";
            g.colonKeys = true;
            add(L" .json .jsonl .ndjson .jsonc .json5 .geojson .topojson .webmanifest .har .jsonld .ipynb .code-workspace "
                L".sublime-project .sublime-settings .babelrc .eslintrc .swcrc .avsc .arb .tfstate .jsonnet .libsonnet "
                L".ron .hjson .vsconfig .asmdef .uproject .uplugin ", g);
        }
        {
            auto g = hashLike(L"and as assert async await break class continue def del elif else except finally for "
                L"from global if import in is lambda nonlocal not or pass raise return try while with yield match "
                L"case", L"int float str bool list dict set tuple bytes object type complex frozenset self cls",
                L"True False None");
            g.triple = L"\"'";
            g.at = g.pascal = true;
            add(L" .py .pyw .pyi .bzl .bazel .star .wsgi .pyx .pxd .gyp .gypi .gn .gni ", g);
            g = hashLike(L"alias and begin break case class def defined? do else elsif end ensure for if in module "
                L"next nil not or redo rescue retry return self super then undef unless until when while yield "
                L"require require_relative include extend prepend attr_accessor attr_reader attr_writer puts print "
                L"lambda proc public private protected module_function raise fail loop catch throw block_given? "
                L"define_method __FILE__ __method__ __dir__",
                L"", L"true false nil");
            g.pascal = g.symbols = true;
            g.heredoc = 1;
            g.blockOpen = L"=begin";
            g.blockClose = L"=end";
            add(L" .rb .rbw .ru .rake .gemspec .podspec .rbi .jbuilder .thor .cr ", g);
            g = cLike(L"abstract and array as break callable case catch class clone const continue declare default "
                L"do echo else elseif empty extends final finally fn for foreach function global goto if implements "
                L"include include_once instanceof insteadof interface isset list match namespace new or print "
                L"private protected public readonly require require_once return static switch throw trait try unset "
                L"use var while xor yield", L"int float string bool array object mixed void iterable self parent",
                L"true false null TRUE FALSE NULL");
            g.comment2 = L"#";
            g.dollar = g.pascal = true;
            g.heredoc = 2;
            add(L" .php .phps .php5 .php7 ", g);
            g = hashLike(L"my our local sub if elsif else unless while until for foreach do return last next redo "
                L"use no package require print say and or not eq ne lt gt le ge cmp qw", L"", L"");
            g.dollar = true;
            g.heredoc = 1;
            add(L" .pl .pm .pod .psgi .plx .raku .rakumod .p6 ", g);
            g = hashLike(L"if else repeat while function for next break in library require", L"",
                L"TRUE FALSE NULL NA NaN Inf");
            add(L" .r ", g);
            g = hashLike(L"abstract baremodule begin break catch const continue do else elseif end export finally for "
                L"function global if import let local macro module mutable primitive quote return struct try using "
                L"where while", L"Int Float64 String Bool Vector Dict", L"true false nothing missing");
            g.blockOpen = L"#=";
            g.blockClose = L"=#";
            g.triple = L"\"";
            g.nested = true;
            add(L" .jl ", g);
            g = hashLike(L"after and catch cond def defmodule defp defmacro defstruct do else end fn for if import in "
                L"not or quote raise receive require rescue try unless unquote use when with", L"", L"true false nil");
            g.triple = L"\"";
            g.pascal = g.symbols = g.at = true;
            add(L" .ex .exs ", g);
            g = hashLike(L"and as assert await break breakpoint class class_name const continue elif else enum "
                L"extends for func if in is match not onready or pass preload return self signal static super var "
                L"while yield", L"int float String bool Array Dictionary Vector2 Vector3 Node", L"true false null PI TAU");
            g.pascal = true;
            add(L" .gd ", g);
            g = hashLike(L"addr and as asm bind block break case cast concept const continue converter defer discard "
                L"distinct div do echo elif else end enum except export finally for from func if import in include "
                L"interface is isnot iterator let macro method mixin mod nil not notin object of or out proc ptr "
                L"raise ref return shl shr static template try tuple type using var when while xor yield",
                L"int float string bool seq char cstring int8 int16 int32 int64 uint uint8 uint16 uint32 uint64 "
                L"float32 float64 openArray Table HashSet Option", L"true false nil");
            g.triple = L"\"";
            g.blockOpen = L"#[";
            g.blockClose = L"]#";
            g.nested = true;
            add(L" .nim .nims .nimble ", g);
        }
        {
            auto g = Grammar{};
            g.keywords = L"and break do else elseif end for function goto if in local not or repeat return then until while";
            g.literals = L"true false nil";
            g.comment1 = L"--";
            g.blockOpen = L"--[[";
            g.blockClose = L"]]";
            g.multi = L"[[|]]";
            add(L" .lua .luau .rockspec ", g);
            g = Grammar{};
            g.keywords = L"case class data default deriving do else foreign if import in infix infixl infixr instance "
                L"let module newtype of then type where forall qualified as hiding";
            g.types = L"Int Integer Double Float Bool Char String Maybe Either IO Ordering Word Rational Show Eq Ord "
                L"Num Monad Functor";
            g.literals = L"True False Nothing Just Left Right LT GT EQ";
            g.comment1 = L"--";
            g.blockOpen = L"{-";
            g.blockClose = L"-}";
            g.quotes = L"\"";
            g.pascal = g.nested = true;
            add(L" .hs .elm .purs .idr .agda .lean ", g);
            g = Grammar{};
            g.keywords = L"after and andalso band begin bnot bor bsl bsr bxor case catch cond div end fun if let not of "
                L"or orelse receive rem try when xor";
            g.literals = L"true false undefined";
            g.comment1 = L"%";
            g.quotes = L"\"";
            g.triple = L"\"";   // OTP 27 documentation strings
            g.directive = true;
            add(L" .erl .hrl ", g);
            g = Grammar{};
            g.keywords = L"def defn defn- defmacro defmulti defmethod defprotocol defrecord deftype if let letfn fn do "
                L"loop recur cond case when when-not when-let if-let if-not ns require use import try catch finally "
                L"throw quote var and or not lambda define set! begin defvar defun setq progn";
            g.literals = L"true false nil t";
            g.comment1 = L";";
            g.blockOpen = L"#|";
            g.blockClose = L"|#";
            g.quotes = L"\"";
            g.multi = L"\"|\"";   // docstrings run over several lines
            g.hyphen = g.symbols = g.nested = g.escape = g.chars = true;
            add(L" .clj .cljs .cljc .edn .lisp .el .scm .rkt .lsp .fnl .wat .wast ", g);
            g = Grammar{};
            g.keywords = L"abstract and as assert base begin class default delegate do done downcast downto elif else "
                L"end exception extern finally fixed for fun function global if in inherit inline interface internal "
                L"lazy let match member module mutable namespace new null of open or override private public rec "
                L"return sig static struct then to try type upcast use val void when while with yield";
            g.types = L"int float string bool unit obj list option";
            g.literals = L"true false null";
            g.comment1 = L"//";
            g.blockOpen = L"(*";
            g.blockClose = L"*)";
            g.quotes = L"\"";
            g.triple = L"\"";
            g.attrOpen = L"[<";
            g.attrClose = L">]";
            g.nested = g.pascal = true;
            add(L" .fs .fsx .fsi ", g);
            g = Grammar{};
            g.keywords = L"and as assert asr begin class constraint do done downto else end exception external for fun "
                L"function functor if in include inherit initializer land lazy let lor lsl lsr lxor match method mod "
                L"module mutable new nonrec object of open or private rec sig struct then to try type val virtual "
                L"when while with";
            g.types = L"int float string bool char unit list option array ref exn bytes int32 int64 nativeint";
            g.literals = L"true false None Some Ok Error";
            g.blockOpen = L"(*";
            g.blockClose = L"*)";
            g.quotes = L"\"";
            g.nested = g.pascal = true;
            add(L" .ml .mli .sml ", g);
            g = Grammar{};
            g.keywords = L"AddHandler AddressOf Alias And AndAlso As ByRef ByVal Call Case Catch Class Const Continue "
                L"Dim Do Each Else ElseIf End Enum Event Exit Finally For Friend Function Get Handles If Implements "
                L"Imports In Inherits Interface Is Let Lib Like Loop Me Module MustInherit MustOverride MyBase "
                L"Namespace New Next Not Of On Operator Option Optional Or OrElse Overloads Overridable Overrides "
                L"ParamArray Partial Private Property Protected Public RaiseEvent ReadOnly ReDim Resume Return Select "
                L"Set Shadows Shared Static Step Stop Structure Sub SyncLock Then Throw To Try TypeOf Using When While "
                L"With WriteOnly";
            g.types = L"Boolean Byte Char Date Decimal Double Integer Long Object Short Single String Variant";
            g.literals = L"True False Nothing";
            g.comment1 = L"'";
            g.quotes = L"\"";
            g.fold = true;
            add(L" .vb .vbs .bas .vba ", g);
            g = cLike(L"align allowzero and anyframe anytype asm async await break catch comptime const continue defer "
                L"else enum errdefer error export extern fn for if inline noalias nosuspend opaque or orelse packed "
                L"pub resume return linksection struct suspend switch test threadlocal try union unreachable "
                L"usingnamespace var volatile while",
                L"bool void noreturn type anyerror u8 u16 u32 u64 usize i8 i16 i32 i64 isize f32 f64 comptime_int",
                L"true false null undefined");
            g.at = g.pascal = true;
            g.lineStr = L"\\\\";
            add(L" .zig ", g);
            g = cLike(L"syntax package import option message enum service rpc returns oneof map reserved extensions "
                L"extend repeated optional required stream public weak",
                L"double float int32 int64 uint32 uint64 sint32 sint64 fixed32 fixed64 sfixed32 sfixed64 bool string "
                L"bytes", L"true false");
            g.pascal = true;
            add(L" .proto .thrift .fbs .avdl .smithy ", g);
            g = hashLike(L"query mutation subscription fragment on type interface union enum input scalar directive "
                L"extend schema implements", L"Int Float String Boolean ID", L"true false null");
            g.triple = L"\"";
            g.pascal = g.dollar = g.at = true;
            add(L" .graphql .gql ", g);
            g = cLike(L"resource variable output module provider data locals terraform required_providers backend for "
                L"for_each in if else count depends_on lifecycle provisioner dynamic content moved import check removed "
                L"source version",
                L"string number bool list map set object tuple any", L"true false null");
            g.comment2 = L"#";
            g.quotes = L"\"";
            g.assign = true;
            g.heredoc = 1;
            add(L" .tf .tfvars .hcl ", g);
            g = hashLike(L"let in if then else with inherit rec import assert or", L"builtins pkgs lib", L"true false null");
            g.blockOpen = L"/*";
            g.blockClose = L"*/";
            g.quotes = L"\"";
            g.multi = L"''|''";
            g.assign = true;
            add(L" .nix ", g);
            g = cLike(L"if else for while do break continue return discard struct uniform varying attribute in out "
                L"inout const layout precision highp mediump lowp flat smooth centroid buffer shared patch cbuffer "
                L"tbuffer fn var let override alias",
                L"void bool int uint float double vec2 vec3 vec4 ivec2 ivec3 ivec4 uvec2 uvec3 uvec4 bvec2 bvec3 "
                L"bvec4 mat2 mat3 mat4 sampler2D samplerCube half float2 float3 float4 float2x2 float3x3 float4x4 "
                L"int2 int3 int4 uint2 uint3 uint4 f32 i32 u32 vec2f vec3f vec4f mat4x4f texture_2d sampler "
                L"Texture2D SamplerState", L"true false");
            g.preproc = g.at = true;
            add(L" .glsl .hlsl .wgsl .frag .vert .comp .fx .geom .tesc .tese .compute .fsh .vsh .glslf .glslv .cginc "
                L".hlsli .shader .usf .ush .gdshader ", g);
            g = Grammar{};
            g.assembly = 2;
            g.fold = true;
            add(L" .asm .nasm ", g);
            g.assembly = 1;
            add(L" .s ", g);
            g = cLike(L"model enum datasource generator type view", L"String Int Boolean DateTime Float Decimal Json "
                L"Bytes BigInt Unsupported", L"true false null");
            g.quotes = L"\"";
            g.at = g.assign = g.pascal = true;
            add(L" .prisma ", g);
        }
        {
            auto g = Grammar{};
            g.keywords = L"select from where insert into values update set delete create alter drop table view index "
                L"database schema column primary key foreign references unique not null default check constraint "
                L"join inner outer left right full cross on using group by having order asc desc limit offset union "
                L"all distinct as case when then else end and or in exists between like is begin commit rollback "
                L"transaction truncate grant revoke with recursive returning if while for loop function procedure "
                L"trigger declare return returns language replace temporary temp cascade restrict add rename to over "
                L"partition window row rows range unbounded preceding following current fetch next only top explain "
                L"analyze pragma vacuum";
            g.types = L"int integer bigint smallint tinyint serial bigserial decimal numeric float double real boolean "
                L"bool char varchar text nvarchar nchar date time timestamp datetime interval json jsonb uuid blob "
                L"bytea binary varbinary money";
            g.literals = L"true false null";
            g.comment1 = L"--";
            g.blockOpen = L"/*";
            g.blockClose = L"*/";
            g.fold = true;
            add(L" .sql .psql .pgsql .plsql .tsql .hql .cql .ddl .dml ", g);
        }
        {
            auto g = hashLike(L"if then elif else fi for while until do done case esac in function select time "
                L"coproc return exit break continue local export readonly declare typeset unset shift set source alias "
                L"unalias eval exec trap wait",
                L"echo printf read cd pwd test ls grep sed awk cat mkdir rm cp mv chmod chown sudo curl wget git npm "
                L"make tar", L"true false");
            g.dollar = g.spaced = true;
            g.heredoc = 1;
            g.quotes = L"\"'`";
            add(L" .sh .bash .zsh .ksh .envrc .bashrc .zshrc .bash_profile .zprofile .zshenv .profile .bash_aliases "
                L".command .csh .tcsh ", g);
            g = hashLike(L"function end if else switch case for in while begin and or not return break continue set "
                L"set_color abbr alias echo printf read test string math contains count status command builtin "
                L"source exit emit argparse functions type", L"", L"true false");
            g.dollar = g.spaced = true;
            add(L" .fish ", g);
            g = Grammar{};
            g.keywords = L"begin break catch class continue data define do dynamicparam else elseif end enum exit "
                L"filter finally for foreach from function if in param process return switch throw trap try until "
                L"using var while workflow hidden static namespace";
            g.types = L"string int bool double datetime array hashtable object pscustomobject void";
            g.literals = L"";
            g.comment1 = L"#";
            g.blockOpen = L"<#";
            g.blockClose = L"#>";
            g.multi = L"@\"|\"@ @'|'@";
            g.fold = g.dollar = g.hyphen = g.cmdlets = true;
            add(L" .ps1 .psm1 ", g);
            g.multi = L"";
            g.assign = true;
            add(L" .psd1 .pssc .psrc ", g);
            g = flavored(Flavor::batch);
            g.types = L"echo set cd chdir dir copy move del erase type md mkdir rd rmdir pushd popd setlocal endlocal "
                L"shift start title cls pause choice ver vol assoc ftype path prompt color mode more sort find findstr "
                L"attrib xcopy robocopy ren rename mklink timeout taskkill tasklist where clip date time verify subst "
                L"tree chcp";
            g.literals = L"on off enabledelayedexpansion disabledelayedexpansion enableextensions disableextensions";
            g.fold = true;
            add(L" .bat .cmd ", g);
            g = hashLike(L"if elseif else endif foreach endforeach while endwhile function endfunction macro "
                L"endmacro return break continue", L"PUBLIC PRIVATE INTERFACE STATIC SHARED MODULE OBJECT REQUIRED "
                L"COMPONENTS", L"TRUE FALSE ON OFF YES NO");
            g.quotes = L"\"";
            g.fold = g.dollar = true;
            add(L" .cmake ", g);
            g = hashLike(L"ifeq ifneq ifdef ifndef else endif include define endef export override vpath", L"", L"");
            g.dollar = g.assign = g.targets = g.spaced = true;
            add(L" .mk ", g);
            g = hashLike(L"FROM RUN CMD LABEL MAINTAINER EXPOSE ENV ADD COPY ENTRYPOINT VOLUME USER WORKDIR ARG ONBUILD "
                L"STOPSIGNAL HEALTHCHECK SHELL AS", L"", L"");
            g.dollar = g.spaced = true;
            add(L" .dockerfile ", g);
            g = hashLike(L"", L"", L"");
            g.spaced = true;
            add(L" .gitignore .dockerignore .gitattributes .npmignore .prettierignore .eslintignore .nvmrc .tool-versions "
                L".mailmap .browserslistrc .yarnrc .htaccess .m3u .m3u8 .pro .pri ", g);
            g = hashLike(L"GET POST PUT PATCH DELETE HEAD OPTIONS HTTP", L"", L"");
            add(L" .http .rest ", g);
            g = hashLike(L"msgid msgid_plural msgstr msgctxt", L"", L"");
            g.quotes = L"\"";
            add(L" .po .pot ", g);
            g = cLike(L"", L"", L"");
            g.quotes = L"\"";
            add(L" .pbxproj .xcconfig .strings ", g);
        }
        {
            auto g = flavored(Flavor::yaml);
            g.literals = L"true false null yes no on off True False Null ~";
            g.comment1 = L"#";
            g.spaced = true;
            add(L" .yaml .yml .prettierrc .stylelintrc .clang-format .clang-tidy .yamllint .sublime-syntax ", g);
            g = flavored(Flavor::ini);
            g.literals = L"true false";
            g.comment1 = L"#";
            add(L" .toml ", g);
            g = flavored(Flavor::ini);
            g.literals = L"true false yes no on off null none nil";
            g.comment1 = L"#";
            g.comment2 = L";";
            g.fold = true;
            add(L" .ini .inf .cfg .conf .editorconfig .gitmodules .gitconfig .npmrc .desktop .url .hgrc .pylintrc .flake8 "
                L".pypirc .wgetrc .curlrc .service .socket .timer .sln ", g);
            g.comment2 = L"!";
            add(L" .properties ", g);
            g = flavored(Flavor::ini);
            g.comment1 = L"#";
            g.dollar = g.spaced = true;
            g.quotes = L"\"'";
            add(L" .env ", g);
            g = flavored(Flavor::markdown);
            add(L" .md .markdown .mdown .mkd .mkdn .mdwn .rmd .qmd ", g);
            g.mdx = true;
            add(L" .mdx ", g);
            add(L" .adoc .asciidoc ", flavored(Flavor::adoc));
            add(L" .rst ", flavored(Flavor::rst));
            add(L" .org ", flavored(Flavor::org));
            g = flavored(Flavor::markup);
            add(L" .xaml .csproj .vbproj .fsproj .vcxproj .props .targets .resx .xsd .xsl .xslt .plist .rss .atom "
                L".kml .gpx .erb .config .jsp .asp .aspx .ascx .master .cshtml .vbhtml .razor .phtml .hbs .handlebars "
                L".mustache .twig .liquid .njk .jinja .jinja2 .j2 .ejs .tpl .ftl .wsdl .xib .storyboard .nuspec .opml "
                L".rdf .owl .xliff .xlf .slnx .manifest .appxmanifest .vsixmanifest .wxs .wxi .wixproj .proj .ruleset "
                L".pubxml .natvis .vsct .vstemplate .dgml .edmx .wsf .hta .ps1xml .psc1 .fodt .fods .fodp .fodg .eex "
                L".heex .leex .drawio .xhtml .xht .xmp .aae .entitlements .xcscheme .stringsdict .tmlanguage .tmtheme "
                L".tmsnippet .tmpreferences .msc .cdxml .runsettings .testsettings .vssettings .vcproj .sqlproj .shproj "
                L".pyproj .njsproj .jsproj .wapproj .qrc .ui .iml .ipr .classpath .admx .adml .mjml .gml .osm .tcx .xspf "
                L".opf .ncx .musicxml .ttml .dfxp .smi .sami ", g);
            g.sfc = true;
            add(L" .vue .svelte .astro ", g);
            g = flavored(Flavor::css);
            g.keywords = L"important";
            g.blockOpen = L"/*";
            g.blockClose = L"*/";
            g.dollar = g.hyphen = g.hash = true;
            add(L" .css .pcss .postcss ", g);
            g.comment1 = L"//";
            g.at = true;
            add(L" .scss .sass .less ", g);
            g = flavored(Flavor::diff);
            add(L" .diff .patch ", g);
            g = flavored(Flavor::subtitle);
            add(L" .srt .vtt .ass .ssa .sub .lrc ", g);
            add(L" .tex .latex .sty .cls .ltx .dtx .bbl ", flavored(Flavor::latex));
            add(L" .bib ", flavored(Flavor::bibtex));
            g = flavored(Flavor::ini);
            add(L" .ics .pls .tscn .tres .adm .pkgdef ", g);
            add(L" .rdp ", flavored(Flavor::rdp));
            add(L" .reg ", flavored(Flavor::reg));
            add(L" .txt .nfo .diz .1st .vcf .vcs .eml .textile .wiki .creole .mediawiki .ris .nbib .enw .sbv ",
                flavored(Flavor::prose));
        }
        {
            // Hardware description, smart contract, Fortran, Pascal, Ada and VHDL, Tcl, AWK and CoffeeScript sources, plus
            // the infrastructure-as-code languages whose files are short and keyword driven.
            auto g = cLike(L"module endmodule macromodule input output inout wire reg tri supply0 supply1 always always_ff "
                L"always_comb always_latch initial assign deassign force release begin end if else case casex casez "
                L"endcase default for foreach while repeat forever do posedge negedge or and not parameter localparam "
                L"defparam generate endgenerate genvar function endfunction task endtask package endpackage import "
                L"export interface endinterface modport program endprogram class endclass extends implements new "
                L"virtual typedef enum struct union packed automatic static const return break continue assert assume "
                L"cover property endproperty sequence endsequence clocking endclocking fork join join_any join_none "
                L"wait disable specify endspecify primitive endprimitive table endtable unique priority inside "
                L"define include ifdef ifndef elsif endif timescale undef default_nettype",
                L"logic bit byte shortint int longint integer real realtime time shortreal string void event chandle "
                L"signed unsigned var",
                L"null");
            g.dollar = true;
            g.quotes = L"\"";
            add(L" .v .sv .svh .vh ", g);
            g = cLike(L"pragma import contract interface library is abstract function modifier event error struct enum "
                L"mapping public private internal external view pure payable constant immutable override virtual "
                L"returns return if else for while do break continue emit require assert revert new delete memory "
                L"storage calldata using constructor fallback receive indexed anonymous unchecked try catch assembly "
                L"type transient",
                L"address bool string bytes byte int uint int8 int16 int32 int64 int128 int256 uint8 uint16 uint32 "
                L"uint64 uint128 uint256 bytes1 bytes2 bytes4 bytes8 bytes16 bytes32 fixed ufixed",
                L"true false wei gwei ether seconds minutes hours days weeks this super msg block tx now");
            g.pascal = true;
            add(L" .sol ", g);
            g = Grammar{};
            g.keywords = L"program endprogram module endmodule submodule subroutine function contains use implicit none "
                L"if then else elseif endif end do enddo while select case endselect default call return stop exit "
                L"cycle allocate deallocate allocatable intent in out inout parameter dimension pointer target save "
                L"public private protected interface endinterface type endtype where endwhere forall endforall print "
                L"write read open close format external intrinsic only include data common equivalence namelist "
                L"elemental pure recursive result block endblock associate endassociate procedure generic class "
                L"abstract extends import";
            g.types = L"integer real double precision complex character logical";
            g.literals = L"true false";
            g.comment1 = L"!";
            g.fold = true;
            add(L" .f90 .f95 .f03 .f08 .f .for .fpp ", g);
            g = Grammar{};
            g.keywords = L"program unit library uses interface implementation initialization finalization begin end var "
                L"const type procedure function constructor destructor class record object property private protected "
                L"public published strict if then else case of for to downto while do repeat until with try except "
                L"finally raise exit break continue goto label array set file packed inherited override virtual "
                L"abstract overload reintroduce forward inline is as in not and or xor div mod shl shr out";
            g.types = L"integer cardinal byte word shortint smallint longint int64 uint64 boolean char widechar ansichar "
                L"string ansistring widestring shortstring unicodestring real single double extended comp currency "
                L"pointer variant tobject exception";
            g.literals = L"true false nil";
            g.comment1 = L"//";
            g.blockOpen = L"{";
            g.blockClose = L"}";
            g.quotes = L"'";
            g.fold = g.pascal = true;
            add(L" .pas .dpr .lpr ", g);
            g = Grammar{};
            g.keywords = L"abort abs abstract accept access aliased all and array at begin body case constant declare "
                L"delay delta digits do else elsif end entry exception exit for function generic goto if in interface "
                L"is limited loop mod new not null of or others out overriding package pragma private procedure "
                L"protected raise range record rem renames requeue return reverse select separate some subtype "
                L"synchronized tagged task terminate then type until use when while with xor";
            g.types = L"integer natural positive float boolean character string wide_string duration long_integer "
                L"long_float short_integer";
            g.literals = L"true false";
            g.comment1 = L"--";
            g.quotes = L"\"";
            g.fold = g.pascal = true;
            add(L" .ada .adb .ads ", g);
            g = Grammar{};
            g.keywords = L"library use entity is port map generic architecture of begin end process signal variable "
                L"constant type subtype component if then elsif else case when others for loop while generate "
                L"function procedure return package body in out inout buffer wait until after to downto and or not "
                L"nand nor xor xnor rem mod abs null open with select assert report severity block configuration "
                L"exit next register bus";
            g.types = L"std_logic std_logic_vector std_ulogic std_ulogic_vector bit bit_vector integer natural positive "
                L"boolean character string real time unsigned signed";
            g.literals = L"true false";
            g.comment1 = L"--";
            g.quotes = L"\"";
            g.fold = true;
            add(L" .vhd .vhdl ", g);
            g = hashLike(L"proc set unset puts if else elseif for foreach while switch break continue return expr incr "
                L"append lappend lindex llength lsearch lsort lrange lreplace list string regexp regsub format scan "
                L"array dict namespace variable global upvar uplevel eval source package require provide catch error "
                L"try finally after vwait bind pack grid place button label entry frame canvas text toplevel wm "
                L"open close gets read file exit",
                L"", L"true false");
            g.dollar = g.spaced = true;
            g.quotes = L"\"";
            add(L" .tcl .tk ", g);
            g = hashLike(L"BEGIN END BEGINFILE ENDFILE if else while for do break continue next nextfile exit return "
                L"function func delete in getline print printf switch case default",
                L"NR NF FS OFS ORS RS FILENAME FNR SUBSEP RSTART RLENGTH ENVIRON ARGC ARGV CONVFMT IGNORECASE", L"");
            g.dollar = true;
            g.quotes = L"\"";
            add(L" .awk ", g);
            g = hashLike(L"if else unless then for in of by when while until loop switch try catch finally throw return "
                L"break continue class extends super new this and or not is isnt do typeof instanceof delete await "
                L"yield import export from as default",
                L"", L"true false yes no on off null undefined NaN Infinity");
            g.triple = L"\"'";
            g.at = g.pascal = true;
            add(L" .coffee .litcoffee ", g);
            g = cLike(L"param var resource module output targetScope import using type func metadata existing for in if "
                L"else",
                L"string int bool object array secure", L"true false null");
            g.quotes = L"'";
            g.multi = L"'''|'''";
            g.at = true;
            add(L" .bicep ", g);
            g = hashLike(L"package import default not some in every if else with as contains", L"",
                L"true false null");
            g.quotes = L"\"";
            g.multi = L"`|`";
            add(L" .rego ", g);
            g = cLike(L"package import let if for in", L"string int float bool number bytes", L"true false null");
            g.quotes = L"\"'";
            g.colonKeys = true;
            add(L" .cue ", g);
        }
        return v;
    }();
    return entries;
}
const Grammar& plain() {
    static const Grammar g = flavored(Flavor::plain);
    return g;
}
// Fence info strings use language names rather than file extensions.
std::string aliased(std::string ext) {
    struct Alias { std::string_view name, extension; };
    static constexpr Alias aliases[]{
        {".python", ".py"}, {".javascript", ".js"}, {".typescript", ".ts"}, {".powershell", ".ps1"},
        {".pwsh", ".ps1"}, {".shell", ".sh"}, {".console", ".sh"}, {".terminal", ".sh"}, {".rust", ".rs"},
        {".csharp", ".cs"}, {".c#", ".cs"}, {".c++", ".cpp"}, {".golang", ".go"}, {".html", ".xaml"},
        {".xml", ".xaml"}, {".svg", ".xaml"}, {".ini", ".cfg"}, {".make", ".mk"}, {".makefile", ".mk"},
        {".kotlin", ".kt"}, {".ruby", ".rb"}, {".objc", ".c"}, {".text", ".none"}, {".txt", ".none"},
        {".cuda", ".cu"}, {".haskell", ".hs"}, {".ocaml", ".ml"}, {".fsharp", ".fs"}, {".erlang", ".erl"},
        {".elixir", ".ex"}, {".clojure", ".clj"}, {".terraform", ".tf"}, {".protobuf", ".proto"},
        {".assembly", ".s"}, {".gas", ".s"}, {".emacs-lisp", ".el"}, {".elisp", ".el"}, {".perl", ".pl"},
        {".bibtex", ".bib"}, {".docker", ".dockerfile"}, {".objective-c", ".c"}, {".verilog", ".v"},
        {".systemverilog", ".sv"}, {".solidity", ".sol"}, {".fortran", ".f90"}, {".pascal", ".pas"},
        {".delphi", ".pas"}, {".coffeescript", ".coffee"}};
    for (const auto& [name, extension] : aliases) if (ext == name) return std::string(extension);
    return ext;
}
}

const Grammar& grammarFor(std::string_view extension) {
    std::wstring needle = L" ";
    for (char c : extension) needle += static_cast<wchar_t>(c >= 'A' && c <= 'Z' ? c + 32 : c);
    needle += L' ';
    for (const auto& entry : table())
        if (entry.extensions.contains(needle)) return entry.grammar;
    return plain();
}
bool highlighted(std::string_view extension) { return grammarFor(extension).flavor != Flavor::plain; }
bool wraps(const Grammar& grammar) {
    return grammar.flavor == Flavor::prose || grammar.flavor == Flavor::ini || grammar.flavor == Flavor::reg ||
           grammar.flavor == Flavor::batch;
}
namespace {
// Wrapped pages show a long line in several rows, so their lexer reads further into it.
size_t lineLimit(const Grammar& grammar) { return wraps(grammar) ? 4096 : 512; }
}

Lexer::Lexer(const Lexer& other)
    : grammar_(other.grammar_), mode_(other.mode_), quote_(other.quote_), depth_(other.depth_), aux_(other.aux_),
      started_(other.started_), tag_(other.tag_),
      inner_(other.inner_ ? std::make_unique<Lexer>(*other.inner_) : nullptr) {}
Lexer& Lexer::operator=(const Lexer& other) {
    if (this != &other) *this = Lexer(other);
    return *this;
}

// Index just past the comment terminator, or npos when the comment goes on. Nested comments count in depth_.
size_t Lexer::blockEnd(View s, size_t from) {
    const Grammar& g = *grammar_;
    if (!g.nested) {
        const auto end = s.find(g.blockClose, from);
        return end == npos ? npos : end + g.blockClose.size();
    }
    for (size_t i = from; i < s.size();) {
        const View rest = s.substr(i);
        if (rest.starts_with(g.blockOpen)) { ++depth_; i += g.blockOpen.size(); }
        else if (rest.starts_with(g.blockClose)) {
            i += g.blockClose.size();
            if (depth_ > 0) --depth_;
            if (depth_ == 0) return i;
        } else ++i;
    }
    return npos;
}
// Start of the delimiter in tag_ that closes a multi-line string, or npos.
size_t Lexer::textEnd(View s, size_t from) const {
    for (size_t i = from; i < s.size(); ++i) {
        if (grammar_->escape && s[i] == L'\\') { ++i; continue; }
        if (s.substr(i).starts_with(tag_)) return i;
    }
    return npos;
}
// `<<EOF`, `<<-EOF`, `<<~EOF`, `<<"EOF"` and PHP's `<<<EOT`: the body is string text up to the terminator line.
size_t Lexer::heredocStart(View s, size_t at, std::vector<Span>& out) {
    const size_t arrows = grammar_->heredoc == 2 ? 3 : 2;
    size_t j = at;
    for (size_t k = 0; k < arrows; ++k, ++j)
        if (j >= s.size() || s[j] != L'<') return at;
    if (j < s.size() && s[j] == L'<') return at;
    if (grammar_->heredoc == 1 && j < s.size() && (s[j] == L'-' || s[j] == L'~')) ++j;
    wchar_t quote = 0;
    if (j < s.size() && (s[j] == L'"' || s[j] == L'\'')) quote = s[j++];
    const auto name = j;
    while (j < s.size() && ident(s[j])) ++j;
    if (j == name || (!quote && !upper(s[name]) && s[name] != L'_')) return at;
    const auto end = j;
    if (quote) {
        if (j >= s.size() || s[j] != quote) return at;
        ++j;
    }
    tag_.assign(s.substr(name, end - name));
    mode_ = Mode::heredoc;
    emit(out, at, j, Kind::keyword);
    return j;
}

void Lexer::code(View s, size_t i, std::vector<Span>& out) {
    const Grammar& g = *grammar_;
    Kind forced = Kind::plain;
    const auto first = skip(s, 0);
    auto commentAt = [&](size_t at) {
        const View rest = s.substr(at);
        const bool hit = (!g.comment1.empty() && rest.starts_with(g.comment1)) ||
                         (!g.comment2.empty() && rest.starts_with(g.comment2));
        return hit && (!g.spaced || at == 0 || space(s[at - 1]));
    };
    if (mode_ == Mode::block) {
        const auto end = blockEnd(s, i);
        if (end == npos) { emit(out, i, s.size(), Kind::comment); return; }
        emit(out, i, end, Kind::comment);
        i = end;
        mode_ = Mode::none;
    } else if (mode_ == Mode::triple) {
        const wchar_t closing[3]{quote_, quote_, quote_};
        const auto end = s.find(View(closing, 3), i);
        if (end == npos) { emit(out, i, s.size(), Kind::string); return; }
        emit(out, i, end + 3, Kind::string);
        i = end + 3;
        mode_ = Mode::none;
    } else if (mode_ == Mode::text) {
        const auto end = textEnd(s, i);
        if (end == npos) { emit(out, i, s.size(), Kind::string); return; }
        emit(out, i, end + tag_.size(), Kind::string);
        i = end + tag_.size();
        mode_ = Mode::none;
        tag_.clear();
    } else if (mode_ == Mode::heredoc) {
        const auto body = first;
        if (s.substr(body).starts_with(tag_) && (body + tag_.size() == s.size() || !ident(s[body + tag_.size()]))) {
            emit(out, body, body + tag_.size(), Kind::keyword);
            i = body + tag_.size();
            mode_ = Mode::none;
            tag_.clear();
        } else {
            emit(out, 0, s.size(), Kind::string);
            return;
        }
    }
    bool launched = false;
    while (i < s.size()) {
        const wchar_t c = s[i];
        if (space(c)) { ++i; continue; }
        const View rest = s.substr(i);
        if (!g.blockOpen.empty() && rest.starts_with(g.blockOpen)) {
            depth_ = 1;
            const auto end = blockEnd(s, i + g.blockOpen.size());
            emit(out, i, end == npos ? s.size() : end, g.nested && rest.starts_with(L"{-#") ? Kind::function : Kind::comment);
            if (end == npos) { mode_ = Mode::block; return; }
            i = end;
            continue;
        }
        if (commentAt(i)) { emit(out, i, s.size(), Kind::comment); return; }
        if (g.directive && c == L'-' && i == first && i + 1 < s.size() && lower(s[i + 1])) {
            size_t j = i + 1;
            while (j < s.size() && ident(s[j])) ++j;
            emit(out, i, j, Kind::keyword);
            i = j;
            continue;
        }
        if (!g.lineStr.empty() && rest.starts_with(g.lineStr)) { emit(out, i, s.size(), Kind::string); return; }
        if (const auto open = wordAt(g.attrOpen, rest)) {
            const auto close = s.find(g.attrClose, i + open);
            const auto stop = close == npos ? s.size() : close + g.attrClose.size();
            emit(out, i, stop, Kind::function);
            i = stop;
            continue;
        }
        if (g.launch && (rest.starts_with(L"<<<") || (launched && rest.starts_with(L">>>")))) {
            launched = true;
            emit(out, i, i + 3, Kind::keyword);
            i += 3;
            continue;
        }
        if (g.chars && c == L'\\' && i + 1 < s.size()) {
            size_t j = i + 2;
            if (alpha(s[i + 1])) while (j < s.size() && ident(s[j])) ++j;
            emit(out, i, j, Kind::string);
            i = j;
            continue;
        }
        if (const auto pair = pairAt(g.multi, rest); pair.open) {
            tag_ = pair.close;
            const auto end = textEnd(s, i + pair.open);
            if (end == npos) { emit(out, i, s.size(), Kind::string); mode_ = Mode::text; return; }
            emit(out, i, end + tag_.size(), Kind::string);
            i = end + tag_.size();
            tag_.clear();
            continue;
        }
        if (g.heredoc && c == L'<') {
            if (const auto after = heredocStart(s, i, out); after != i) { i = after; continue; }
        }
        if (g.preproc && c == L'#' && i == first) {
            auto j = skip(s, i + 1);
            const auto name = j;
            while (j < s.size() && ident(s[j])) ++j;
            emit(out, i, j, Kind::keyword);
            const auto word = s.substr(name, j - name);
            const auto open = skip(s, j);
            if ((word == L"include" || word == L"import") && open < s.size() && s[open] == L'<') {
                const auto close = s.find(L'>', open);
                const auto stop = close == npos ? s.size() : close + 1;
                emit(out, open, stop, Kind::string);
                j = stop;
            }
            i = j;
            continue;
        }
        if (!g.triple.empty() && (c == L'"' || c == L'\'') && g.triple.contains(c) && rest.size() >= 3 &&
            rest[1] == c && rest[2] == c) {
            const wchar_t closing[3]{c, c, c};
            const auto end = s.find(View(closing, 3), i + 3);
            if (end == npos) { emit(out, i, s.size(), Kind::string); mode_ = Mode::triple; quote_ = c; return; }
            emit(out, i, end + 3, Kind::string);
            i = end + 3;
            continue;
        }
        if (g.quotes.contains(c)) {
            size_t j = i + 1;
            while (j < s.size() && s[j] != c) j += s[j] == L'\\' ? 2 : 1;
            j = std::min(j + 1, s.size());
            auto kind = Kind::string;
            if (g.colonKeys) {
                const auto after = skip(s, j);
                if (after < s.size() && s[after] == L':') kind = Kind::property;
            }
            emit(out, i, j, kind);
            i = j;
            continue;
        }
        if (g.hash && c == L'#') {
            size_t j = i + 1;
            while (j < s.size() && (digit(s[j]) || (s[j] >= L'a' && s[j] <= L'f') || (s[j] >= L'A' && s[j] <= L'F'))) ++j;
            if (const auto n = j - i - 1; n == 3 || n == 4 || n == 6 || n == 8) { emit(out, i, j, Kind::number); i = j; continue; }
        }
        if (g.dollar && c == L'$') {
            size_t j = i + 1;
            if (j < s.size() && s[j] == L'{') {
                const auto close = s.find(L'}', j);
                j = close == npos ? s.size() : close + 1;
            } else if (j < s.size() && s[j] == L'(') {
                const auto close = s.find(L')', j);
                const auto inner = close == npos ? View{} : s.substr(j + 1, close - j - 1);
                if (!inner.empty() && inner.find_first_of(L" \t") == npos) j = close + 1;
            } else {
                while (j < s.size() && (ident(s[j]) || (s[j] == L':' && j + 1 < s.size() && ident(s[j + 1])))) ++j;
                if (j == i + 1 && j < s.size() && (g.targets ? View(L"@?!$#*-<^+%") : View(L"@?!$#*-")).contains(s[j])) ++j;
            }
            emit(out, i, j, j > i + 1 ? Kind::property : Kind::plain);
            i = std::max(j, i + 1);
            continue;
        }
        if (g.at && c == L'@' && i + 1 < s.size() &&
            (ident(s[i + 1]) || (s[i + 1] == L'@' && i + 2 < s.size() && ident(s[i + 2])))) {
            size_t j = i + 2;
            while (j < s.size() && (ident(s[j]) || s[j] == L'.')) ++j;
            emit(out, i, j, Kind::function);
            i = j;
            continue;
        }
        if (g.symbols && c == L':' && i + 1 < s.size() && (alpha(s[i + 1]) || s[i + 1] == L'_') &&
            (i == 0 || !(ident(s[i - 1]) || s[i - 1] == L':'))) {
            size_t j = i + 1;
            while (j < s.size() && (ident(s[j]) || s[j] == L'?' || s[j] == L'!' ||
                   (View(L"-/.").contains(s[j]) && j + 1 < s.size() && ident(s[j + 1])))) ++j;
            emit(out, i, j, Kind::property);
            i = j;
            continue;
        }
        if (g.cmdlets && c == L'-' && i + 1 < s.size() && alpha(s[i + 1]) &&
            (i == 0 || space(s[i - 1]) || s[i - 1] == L'(')) {
            size_t j = i + 1;
            while (j < s.size() && alpha(s[j])) ++j;
            emit(out, i, j, has(psOperators, s.substr(i + 1, j - i - 1), true) ? Kind::keyword : Kind::property);
            i = j;
            continue;
        }
        if (g.backslash && c == L'\\') {
            size_t j = i + 1;
            if (j < s.size() && alpha(s[j])) while (j < s.size() && alpha(s[j])) ++j;
            else j = std::min(j + 1, s.size());
            emit(out, i, j, Kind::keyword);
            i = j;
            continue;
        }
        if (digit(c) || (c == L'.' && i + 1 < s.size() && digit(s[i + 1]))) {
            size_t j = i + 1;
            const bool radix = c == L'0' && j < s.size() && View(L"xXbBoO").contains(s[j]);
            while (j < s.size()) {
                const auto d = s[j];
                const bool exponent = (d == L'+' || d == L'-') && !radix && (s[j - 1] == L'e' || s[j - 1] == L'E');
                if (ident(d) || exponent || (d == L'.' && j + 1 < s.size() && digit(s[j + 1]))) ++j;
                else break;
            }
            emit(out, i, j, Kind::number);
            i = j;
            continue;
        }
        if (alpha(c) || c == L'_') {
            size_t j = i + 1;
            while (j < s.size() && (ident(s[j]) || (g.hyphen && s[j] == L'-' && j + 1 < s.size() && alpha(s[j + 1])))) ++j;
            const auto word = s.substr(i, j - i);
            const bool call = j < s.size() && s[j] == L'(';
            Kind kind = Kind::plain;
            if (forced != Kind::plain) {
                kind = forced;
                forced = Kind::plain;
            } else if (g.symbols && j < s.size() && s[j] == L':' && j + 1 < s.size() && space(s[j + 1])) {
                kind = Kind::property;
            } else if (has(g.keywords, word, g.fold)) {
                kind = Kind::keyword;
                if (has(typeIntro, word, g.fold)) {
                    const auto next = skip(s, j);
                    if (word != L"type" || (next > j && next < s.size() && alpha(s[next]))) forced = Kind::type;
                } else if (has(functionIntro, word, g.fold)) {
                    forced = Kind::function;
                }
            } else if (has(g.literals, word, g.fold)) {
                kind = Kind::keyword;
            } else if (has(g.types, word, g.fold)) {
                kind = Kind::type;
            } else if (g.cmdlets && word.contains(L'-') && upper(word[0])) {
                kind = Kind::function;
            } else if (call) {
                kind = Kind::function;
            } else if (g.bang && j < s.size() && s[j] == L'!') {
                kind = Kind::function;
                ++j;
            } else if (g.pascal && upper(word[0]) && word.size() > 1 && std::ranges::any_of(word, lower)) {
                kind = Kind::type;
            } else if (g.colonKeys) {
                const auto after = skip(s, j);
                if (after < s.size() && s[after] == L':') kind = Kind::property;
            }
            emit(out, i, j, kind);
            i = j;
            continue;
        }
        if (c == L'{' || c == L'(' || c == L';' || c == L'=') forced = Kind::plain;
        ++i;
    }
}

void Lexer::yaml(View s, std::vector<Span>& out) {
    size_t i = skip(s, 0);
    if (i >= s.size()) return;
    if (i == 0 && (s.starts_with(L"---") || s.starts_with(L"..."))) { emit(out, 0, s.size(), Kind::heading); return; }
    if (s[i] == L'#') { emit(out, i, s.size(), Kind::comment); return; }
    while (s.substr(i).starts_with(L"- ")) i = skip(s, i + 2);
    size_t keyEnd = npos;
    if (i < s.size() && (s[i] == L'"' || s[i] == L'\'')) {
        const auto close = s.find(s[i], i + 1);
        if (close != npos) {
            const auto after = skip(s, close + 1);
            if (after < s.size() && s[after] == L':') keyEnd = close + 1;
        }
    } else {
        for (size_t j = i; j < s.size(); ++j) {
            if (s[j] == L'#' && j > i && space(s[j - 1])) break;
            if (s[j] == L':' && (j + 1 == s.size() || space(s[j + 1]))) { keyEnd = j; break; }
            if (s[j] == L'"' || s[j] == L'\'') break;
        }
    }
    if (keyEnd != npos && keyEnd > i) {
        emit(out, i, keyEnd, Kind::property);
        const auto colon = s.find(L':', keyEnd);
        i = colon == npos ? s.size() : colon + 1;
    }
    code(s, i, out);
}

namespace {
bool hexDigit(wchar_t c) { return digit(c) || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F'); }
bool asciiAlpha(wchar_t c) { return lower(c) || upper(c); }
View trimmed(View s) {
    s.remove_prefix(skip(s, 0));
    while (!s.empty() && space(s.back())) s.remove_suffix(1);
    return s;
}
// A token may begin here: the text before it is not part of a word.
bool tokenStart(View s, size_t at) { return at == 0 || !(ident(s[at - 1]) || s[at - 1] == L'.' || s[at - 1] == L'-'); }
// A word is letters and digits, joined by an inner dot, hyphen or apostrophe.
size_t wordEnd(View s, size_t from) {
    size_t j = from;
    while (j < s.size()) {
        if (ident(s[j])) ++j;
        else if ((s[j] == L'.' || s[j] == L'-' || s[j] == L'\'') && j + 1 < s.size() && ident(s[j + 1])) j += 2;
        else break;
    }
    return j;
}
// A number at `from`: decimal, hex, float, version, date, clock time or address. `units` lets a short suffix (px, MB,
// s) belong to it; a percent sign always does. Returns `from` when the text is no number.
size_t numberEnd(View s, size_t from, bool units) {
    const auto n = s.size();
    size_t j = from;
    if (j < n && (s[j] == L'-' || s[j] == L'+')) ++j;
    if (j >= n || !digit(s[j])) return from;
    if (s[j] == L'0' && j + 2 < n && (s[j + 1] == L'x' || s[j + 1] == L'X') && hexDigit(s[j + 2])) {
        for (j += 2; j < n && hexDigit(s[j]); ++j) {}
    } else {
        while (j < n) {
            const bool digitNext = j + 1 < n && digit(s[j + 1]);
            if (digit(s[j])) ++j;
            else if (digitNext && (s[j] == L'.' || s[j] == L':' || s[j] == L'-' || s[j] == L'/')) j += 2;
            else if (digitNext && s[j] == L'T' && digit(s[j - 1])) j += 2;   // 2024-01-15T10:30:00
            else if ((s[j] == L'e' || s[j] == L'E') && j + 1 < n &&
                     (digit(s[j + 1]) || ((s[j + 1] == L'-' || s[j + 1] == L'+') && j + 2 < n && digit(s[j + 2])))) j += 2;
            else break;
        }
    }
    if (j < n && s[j] == L'%') ++j;
    else if (units) {
        auto end = j;
        while (end < n && asciiAlpha(s[end])) ++end;
        if (end - j <= 4) j = end;
    }
    return j < n && ident(s[j]) ? from : j;   // `12abc` and `1a2b` are words
}
// `#rgb`, `#rgba`, `#rrggbb` and `#rrggbbaa`.
size_t colorEnd(View s, size_t at) {
    size_t j = at + 1;
    while (j < s.size() && hexDigit(s[j])) ++j;
    const auto digits = j - at - 1;
    return (digits == 3 || digits == 4 || digits == 6 || digits == 8) && (j >= s.size() || !ident(s[j])) ? j : at;
}
// `{8-4-4-4-12}` hex digits, with or without the braces.
size_t guidEnd(View s, size_t at) {
    const size_t braces = s[at] == L'{' ? 1 : 0;
    const size_t first = at + braces;
    if (first + 36 + braces > s.size()) return at;
    for (size_t k = 0; k < 36; ++k) {
        const bool dash = k == 8 || k == 13 || k == 18 || k == 23;
        if (dash ? s[first + k] != L'-' : !hexDigit(s[first + k])) return at;
    }
    const size_t end = first + 36;
    if (braces) return s[end] == L'}' ? end + 1 : at;
    return end < s.size() && ident(s[end]) ? at : end;
}
// `%NAME%`, `${NAME}`, `$(NAME)`, `$NAME` and the `%U` field codes of desktop entries; `at` when none starts here.
size_t variableEnd(View s, size_t at) {
    const auto n = s.size();
    const wchar_t c = s[at];
    if (c == L'%') {
        size_t j = at + 1;
        while (j < n && j - at <= 64 && (ident(s[j]) || View(L".-()~:,").contains(s[j]))) ++j;
        if (j < n && s[j] == L'%' && j > at + 1) return j + 1;
        const bool code = at + 1 < n && asciiAlpha(s[at + 1]) && (at + 2 == n || !ident(s[at + 2]));
        return code && (at == 0 || space(s[at - 1]) || s[at - 1] == L'=' || s[at - 1] == L'"') ? at + 2 : at;
    }
    if (c != L'$' || at + 1 >= n) return at;
    const wchar_t d = s[at + 1];
    if (d == L'{' || d == L'(') {
        const wchar_t close = d == L'{' ? L'}' : L')';
        size_t j = at + 2;
        while (j < n && j - at <= 64 && s[j] != close && !space(s[j])) ++j;
        return j < n && s[j] == close && j > at + 2 ? j + 1 : at;
    }
    if (at > 0 && ident(s[at - 1])) return at;
    if (alpha(d) || d == L'_') {
        size_t j = at + 2;
        while (j < n && ident(s[j])) ++j;
        return j;
    }
    return digit(d) ? at + 2 : at;
}
// A URL (`scheme://rest`) at `at`. It ends at a blank, a quote or an angle bracket, and at `,` or `;` when `list` is set.
size_t urlEnd(View s, size_t at, bool list) {
    size_t j = at;
    while (j < s.size() && j - at < 16 && (asciiAlpha(s[j]) || digit(s[j]) || s[j] == L'+' || s[j] == L'.' || s[j] == L'-')) ++j;
    if (j - at < 2 || !s.substr(j).starts_with(L"://") || j + 3 >= s.size()) return at;
    for (j += 3; j < s.size() && !space(s[j]) && !View(L"\"'<>").contains(s[j]) && !(list && (s[j] == L',' || s[j] == L';')); ++j) {}
    return j;
}
bool pathStart(View s, size_t at) {
    const auto n = s.size();
    const wchar_t c = s[at];
    const wchar_t d = at + 1 < n ? s[at + 1] : 0;
    const wchar_t e = at + 2 < n ? s[at + 2] : 0;
    if (asciiAlpha(c) && d == L':' && (e == L'\\' || e == L'/')) return true;   // C:\dir
    if (c == L'\\') return (d == L'\\' && (ident(e) || e == L'.')) || asciiAlpha(d);   // \\server, \Windows
    if (c == L'/') return ident(d) || View(L".~$%{_").contains(d);
    if (c == L'~') return d == L'/';
    return c == L'.' && (d == L'/' || d == L'\\' || (d == L'.' && (e == L'/' || e == L'\\')));
}
// A path ends at a blank, a separator, a quote or the next variable.
size_t pathEnd(View s, size_t at) {
    size_t j = at;
    while (j < s.size() && !space(s[j]) && !View(L",;\"'<>|").contains(s[j]) && (j == at || variableEnd(s, j) == j)) ++j;
    return j;
}
// A string span that leaves the variables inside it to their own colour.
template <class F>
void stringSpans(View s, size_t from, size_t to, F variableAt, std::vector<Span>& out) {
    const View text = s.substr(0, to);
    size_t piece = from;
    for (size_t j = from; j < to;) {
        const auto end = variableAt(text, j);
        if (end > j) {
            emit(out, piece, j, Kind::string);
            emit(out, j, end, Kind::function);
            piece = j = end;
        } else ++j;
    }
    emit(out, piece, to, Kind::string);
}
bool commentChar(const Grammar& g, wchar_t c) {
    return (c == L';' || c == L'#') && ((!g.comment1.empty() && g.comment1[0] == c) || (!g.comment2.empty() && g.comment2[0] == c));
}

// The value side of a setting: quoted text, variables, GUIDs, colours, URLs, paths, numbers and literal words.
void iniValue(const Grammar& g, View s, size_t from, std::vector<Span>& out) {
    const auto n = s.size();
    for (size_t i = from; i < n;) {
        const wchar_t c = s[i];
        if (space(c)) { ++i; continue; }
        const bool blankBefore = i > 0 && space(s[i - 1]);
        if (blankBefore && commentChar(g, c) && !(c == L'#' && colorEnd(s, i) > i)) { emit(out, i, n, Kind::comment); return; }
        if (blankBefore && c == L'\\' && skip(s, i + 1) >= n) { emit(out, i, i + 1, Kind::muted); return; }
        if ((c == L'"' || c == L'\'') && (i == 0 || !ident(s[i - 1]))) {
            const auto close = s.find(c, i + 1);
            const auto end = close == npos ? n : close + 1;
            const bool signature = close != npos && close > i + 2 && s[i + 1] == L'$' && s[close - 1] == L'$';   // "$Windows NT$"
            if (signature) emit(out, i, end, Kind::string);
            else stringSpans(s, i, end, variableEnd, out);
            i = end;
            continue;
        }
        if (const auto end = variableEnd(s, i); end > i) {
            emit(out, i, end, Kind::function);
            i = end;
            if (i < n && (s[i] == L'\\' || s[i] == L'/')) {   // %SystemRoot%\system32
                const auto stop = pathEnd(s, i);
                emit(out, i, stop, Kind::string);
                i = stop;
            }
            continue;
        }
        if ((c == L'{' || hexDigit(c)) && tokenStart(s, i)) {
            if (const auto end = guidEnd(s, i); end > i) { emit(out, i, end, Kind::number); i = end; continue; }
        }
        if (c == L'#' && (i == 0 || !ident(s[i - 1]))) {
            if (const auto end = colorEnd(s, i); end > i) { emit(out, i, end, Kind::number); i = end; continue; }
        }
        if (tokenStart(s, i) && pathStart(s, i)) {
            const auto end = pathEnd(s, i);
            emit(out, i, end, Kind::string);
            i = end;
            continue;
        }
        if (asciiAlpha(c) && tokenStart(s, i)) {
            if (const auto end = urlEnd(s, i, true); end > i) { emit(out, i, end, Kind::string); i = end; continue; }
        }
        if (alpha(c) || c == L'_') {
            const auto end = wordEnd(s, i);
            if (tokenStart(s, i) && has(g.literals, s.substr(i, end - i), g.fold)) emit(out, i, end, Kind::keyword);
            i = end;
            continue;
        }
        if (digit(c) || ((c == L'-' || c == L'+') && i + 1 < n && digit(s[i + 1]))) {
            if (const auto end = tokenStart(s, i) ? numberEnd(s, i, true) : i; end > i) {
                emit(out, i, end, Kind::number);
                i = end;
            } else i = std::max(wordEnd(s, i), i + 1);
            continue;
        }
        ++i;
    }
}

// `:` separates a key from its value when the key is one unbroken name (`127.0.0.1:80` and `C:\dir` are values).
bool colonKey(View s, size_t first, size_t colon) {
    if (colon + 1 < s.size() && (s[colon + 1] == L'\\' || s.substr(colon + 1).starts_with(L"//"))) return false;
    const View key = trimmed(s.substr(first, colon - first));
    return !key.empty() && !digit(key.front()) && std::ranges::none_of(key, [](wchar_t c) { return space(c); });
}
}

// Settings files (ini, inf, conf, cfg, toml, properties, desktop entries, git and editor configs): `[section]` lines,
// `key = value` lines with typed values, and `;` or `#` comments.
void Lexer::ini(View s, std::vector<Span>& out) {
    const Grammar& g = *grammar_;
    const auto n = s.size();
    const auto first = skip(s, 0);
    if (first >= n) return;
    const View rest = s.substr(first);
    if ((!g.comment1.empty() && rest.starts_with(g.comment1)) || (!g.comment2.empty() && rest.starts_with(g.comment2))) {
        emit(out, first, n, Kind::comment);
        return;
    }
    if (s[first] == L'[') {   // [section], [remote "origin"], [[nested]]
        size_t depth = 0, end = npos;
        for (size_t j = first; j < n && end == npos; ++j) {
            if (s[j] == L'"') {
                const auto close = s.find(L'"', j + 1);
                if (close == npos) break;
                j = close;
            } else if (s[j] == L'[') ++depth;
            else if (s[j] == L']' && --depth == 0) end = j + 1;
        }
        if (end == npos) { emit(out, first, n, Kind::heading); return; }
        const View inside = s.substr(first + 1, end - first - 2);
        const bool array = inside.contains(L',') && (digit(inside.front()) || View(L"\"'-").contains(inside.front()));
        const auto after = skip(s, end);
        if (!array && (after >= n || commentChar(g, s[after]))) {
            emit(out, first, end, Kind::heading);
            emit(out, after, n, Kind::comment);
            return;
        }
        iniValue(g, s, first, out);
        return;
    }
    size_t keyEnd = npos, separator = npos;
    if (s[first] == L'"' || s[first] == L'\'') {
        if (const auto close = s.find(s[first], first + 1); close != npos) {
            const auto after = skip(s, close + 1);
            if (after < n && (s[after] == L'=' || s[after] == L':')) { keyEnd = close + 1; separator = after; }
        }
    } else {
        for (size_t j = first; j < n; ++j) {
            const wchar_t c = s[j];
            if (c == L'=' || (c == L':' && colonKey(s, first, j))) { separator = j; break; }
            if (c == L'"' || (commentChar(g, c) && j > first && space(s[j - 1]))) break;
        }
        if (separator != npos) {
            keyEnd = separator;
            while (keyEnd > first && space(s[keyEnd - 1])) --keyEnd;
        }
    }
    if (separator != npos && keyEnd > first) {
        emit(out, first, keyEnd, Kind::property);
        iniValue(g, s, separator + 1, out);
    } else iniValue(g, s, first, out);
}

// Remote Desktop connection files: `name:type:value`, where the type is s (text), i (integer) or b (binary, in hex).
void Lexer::rdp(View s, std::vector<Span>& out) {
    const auto i = skip(s, 0);
    if (i >= s.size()) return;
    const auto first = s.find(L':', i);
    if (first == npos) return;
    auto end = first;
    while (end > i && space(s[end - 1])) --end;
    emit(out, i, end, Kind::property);
    const auto second = s.find(L':', first + 1);
    if (second != first + 2) {   // not `name:type:value`: the rest is still a value
        emit(out, first + 1, s.size(), Kind::string);
        return;
    }
    emit(out, first + 1, second, Kind::type);
    switch (lowered(s[first + 1])) {
    case L'i': emit(out, second + 1, s.size(), Kind::number); break;
    case L'b': emit(out, second + 1, s.size(), Kind::comment); break;   // credentials and other opaque blobs
    default: emit(out, second + 1, s.size(), Kind::string); break;
    }
}

namespace {
// Index just past the quote that closes the string opening at `at`; `npos` when the line ends first.
size_t quoteEnd(View s, size_t at) {
    for (size_t j = at + 1; j < s.size(); ++j) {
        if (s[j] == L'\\') ++j;
        else if (s[j] == L'"') return j + 1;
    }
    return npos;
}
bool registryHive(View name) {
    return has(L"HKEY_LOCAL_MACHINE HKEY_CURRENT_USER HKEY_CLASSES_ROOT HKEY_USERS HKEY_CURRENT_CONFIG "
               L"HKEY_PERFORMANCE_DATA HKEY_DYN_DATA HKLM HKCU HKCR HKU HKCC HKPD HKDD", name, true);
}
// A `hex:` value runs over the following lines while each line ends with a backslash.
bool regContinues(View s, bool inside) {
    auto end = s.size();
    while (end > 0 && space(s[end - 1])) --end;
    if (end == 0 || s[end - 1] != L'\\') return false;
    if (inside) return true;
    auto i = skip(s, 0);
    if (i >= end) return false;
    if (s[i] == L'@') ++i;
    else if (s[i] == L'"') {
        i = quoteEnd(s.substr(0, end), i);
        if (i == npos) return false;
    } else return false;
    i = skip(s, i);
    if (i >= end || s[i] != L'=') return false;
    i = skip(s, i + 1);
    return i + 3 <= end && same(s.substr(i, 3), L"hex", true);
}
}

// Registry export files (regedit): `[HKEY_…\Key\Path]` headers, `"name"=value` lines, and hex data that continues over
// several lines. `more` tells that the value goes on at the next line; aux_ remembers it for that line.
void Lexer::reg(View s, bool more, std::vector<Span>& out) {
    const bool inside = aux_ != 0;
    const auto n = s.size();
    const auto first = skip(s, 0);
    if (first >= n) return;
    auto end = n;
    while (end > first && space(s[end - 1])) --end;
    const bool cont = more && s[end - 1] == L'\\';
    const auto data = cont ? end - 1 : end;
    if (inside) {
        emit(out, first, data, Kind::number);
        if (cont) emit(out, data, end, Kind::muted);
        return;
    }
    const wchar_t c = s[first];
    if (c == L';') { emit(out, first, end, Kind::comment); return; }
    if (c == L'[') {
        if (first + 1 < n && s[first + 1] == L'-') { emit(out, first, end, Kind::removed); return; }   // [-HKEY_…]: delete
        const auto close = s.rfind(L']');
        const auto stop = close == npos || close <= first ? end : close;
        for (auto from = first + 1; from < stop;) {
            const auto cut = s.find(L'\\', from);
            const bool last = cut == npos || cut >= stop;
            const auto to = last ? stop : cut;
            const bool hive = from == first + 1 && registryHive(s.substr(from, to - from));
            emit(out, from, to, hive ? Kind::type : last ? Kind::function : Kind::heading);
            if (last) break;
            emit(out, to, to + 1, Kind::muted);
            from = to + 1;
        }
        return;
    }
    const View text = s.substr(first, end - first);
    if ((text.size() >= 23 && same(text.substr(0, 23), L"Windows Registry Editor", true)) ||
        (text.size() >= 7 && same(text.substr(0, 7), L"REGEDIT", true))) {
        emit(out, first, end, Kind::keyword);
        return;
    }
    auto i = first;
    if (c == L'@') { emit(out, i, i + 1, Kind::property); ++i; }
    else if (c == L'"') {
        const auto close = quoteEnd(s, i);
        if (close == npos) { emit(out, i, end, Kind::property); return; }
        emit(out, i, close, Kind::property);
        i = close;
    } else return;
    i = skip(s, i);
    if (i >= end || s[i] != L'=') return;
    i = skip(s, i + 1);
    if (i >= end) return;
    if (s[i] == L'"') {
        const auto close = quoteEnd(s, i);
        emit(out, i, close == npos ? end : close, Kind::string);
    } else if (s[i] == L'-') {
        emit(out, i, end, Kind::removed);   // "name"=-: delete the value
    } else if (const auto colon = s.find(L':', i); colon != npos && colon < end) {
        const View word = s.substr(i, colon - i);
        const bool hex = word.size() >= 3 && same(word.substr(0, 3), L"hex", true) && (word.size() == 3 || word[3] == L'(');
        if (hex || same(word, L"dword", true) || same(word, L"qword", true)) {
            emit(out, i, colon + 1, Kind::type);
            emit(out, colon + 1, data, Kind::number);
            if (cont) emit(out, data, end, Kind::muted);
        }
    }
}

namespace {
constexpr View markerWords = L"TODO FIXME XXX NOTE WARNING BUG HACK";

// A line made of one repeated punctuation character from `chars` (`=====`, `-----`, `*****`); that character, or 0.
wchar_t rulerChar(View t, View chars) {
    return t.size() >= 3 && chars.contains(t[0]) && ruler(t, t[0], 3) ? t[0] : 0;
}
// A title in capitals: `INSTALLATION`, `TERMS AND CONDITIONS`.
bool capitals(View t) {
    size_t run = 0, longest = 0;
    for (const wchar_t c : t) {
        if (upper(c) || (c >= 0xc0 && c <= 0xde && c != 0xd7)) longest = std::max(longest, ++run);
        else if (lower(c) || c >= 0x80) return false;
        else run = 0;
    }
    return longest >= 3;
}
// Length of the list marker that starts at `at` (0 when none does): `-`, `*`, `•`, `1.`, `1)`, `(1)`, `a)`, `[x]`. Only a
// marker followed by a blank and some text counts.
size_t bulletEnd(View s, size_t at) {
    const auto n = s.size();
    const wchar_t c = s[at];
    size_t j = 0;
    if (View(L"-*+o\u2022\u25aa\u25e6\u2023\u2013\u2014\u00b7").contains(c)) j = at + 1;
    else if (c == L'[') {
        if (at + 2 >= n || s[at + 2] != L']' || !(s[at + 1] == L' ' || lowered(s[at + 1]) == L'x')) return 0;
        j = at + 3;
    } else if (c == L'(') {
        auto k = at + 1;
        if (k < n && digit(s[k])) {
            while (k < n && digit(s[k]) && k - at <= 3) ++k;
        } else if (k < n && asciiAlpha(s[k])) ++k;
        else return 0;
        if (k >= n || s[k] != L')') return 0;
        j = k + 1;
    } else if (digit(c)) {
        auto k = at;
        while (k < n && digit(s[k]) && k - at < 3) ++k;
        if (k >= n || (s[k] != L'.' && s[k] != L')')) return 0;
        j = k + 1;
    } else if (asciiAlpha(c) && at + 1 < n && s[at + 1] == L')') j = at + 2;
    else return 0;
    return j < n && space(s[j]) && skip(s, j) < n ? j : 0;
}
// The key of a short `Label: value` line (`Author:`, `Build date :`): the index where the key ends, or `at` for none.
size_t labelEnd(View s, size_t at) {
    const auto n = s.size();
    if (at >= n || !asciiAlpha(s[at])) return at;
    size_t j = at, words = 1;
    while (j < n && j - at <= 24) {
        const wchar_t c = s[j];
        if (ident(c) || View(L"-/&'()").contains(c)) ++j;
        else if (c == L' ' && j + 1 < n && ident(s[j + 1])) { ++words; ++j; }
        else break;
    }
    auto colon = j;
    if (colon < n && (s[colon] == L' ' || s[colon] == 0xa0)) ++colon;   // French typography: `Auteur : Jean`
    if (colon >= n || s[colon] != L':' || words > 3 || j - at > 24) return at;
    if (colon + 1 < n && !space(s[colon + 1])) return at;
    return has(markerWords, s.substr(at, j - at), true) ? at : j;
}
// `name@example.org` at `at`; the index where it ends, or `at` when the word is no address.
size_t emailEnd(View s, size_t at) {
    const auto n = s.size();
    auto j = at;
    while (j < n && j - at <= 64 && (ident(s[j]) || View(L"._%+-").contains(s[j]))) ++j;
    if (j == at || j >= n || s[j] != L'@') return at;
    auto k = j + 1;
    size_t dots = 0;
    while (k < n && k - j <= 255 && (ident(s[k]) || s[k] == L'-' || (s[k] == L'.' && k + 1 < n && ident(s[k + 1])))) {
        if (s[k] == L'.') ++dots;
        ++k;
    }
    return dots > 0 ? k : at;
}
// A URL, `www.` address or e-mail address at `at`, without the sentence punctuation or unmatched bracket after it.
size_t linkEnd(View s, size_t at) {
    auto end = urlEnd(s, at, false);
    if (end == at && s.substr(at).starts_with(L"www.") && at + 4 < s.size() && ident(s[at + 4])) {
        while (end < s.size() && !space(s[end]) && !View(L"\"<>").contains(s[end])) ++end;
    }
    if (end == at) end = emailEnd(s, at);
    while (end > at + 1) {
        const wchar_t c = s[end - 1];
        if (View(L".,;:!?'\"").contains(c)) { --end; continue; }
        if (c != L')' && c != L']' && c != L'}') break;
        const wchar_t open = c == L')' ? L'(' : c == L']' ? L'[' : L'{';
        const auto link = s.substr(at, end - at);
        if (std::ranges::count(link, open) >= std::ranges::count(link, c)) break;
        --end;
    }
    return end > at + 1 ? end : at;
}
// The running text of a line: links, quotations, attention markers and numbers.
void proseText(View s, size_t from, std::vector<Span>& out) {
    const auto n = s.size();
    for (auto i = from; i < n;) {
        const wchar_t c = s[i];
        if (c == L'"' || c == 0x201c) {
            const auto close = s.find(c == L'"' ? L'"' : wchar_t(0x201d), i + 1);
            if (close != npos && close > i + 1 && close - i <= 201) {
                emit(out, i, close + 1, Kind::string);
                i = close + 1;
            } else ++i;
            continue;
        }
        const bool signedNumber = (c == L'-' || c == L'+') && i + 1 < n && digit(s[i + 1]) && (i == 0 || space(s[i - 1]) || s[i - 1] == L'(');
        if (!(ident(c) || signedNumber)) { ++i; continue; }
        if (!signedNumber && !tokenStart(s, i)) { i = wordEnd(s, i); continue; }
        if (!signedNumber) {
            if (const auto end = linkEnd(s, i); end > i) { emit(out, i, end, Kind::link); i = end; continue; }
            const auto end = wordEnd(s, i);
            if (has(markerWords, s.substr(i, end - i), false)) { emit(out, i, end, Kind::keyword); i = end; continue; }
        }
        if (const auto end = numberEnd(s, i, false); end > i) {
            emit(out, i, end, Kind::number);
            i = end;
        } else i = signedNumber ? i + 1 : wordEnd(s, i);
    }
}
}

// Plain-text documents: underlined and capitalised headings, rules, list markers, `Label:` keys, links, quotations,
// attention markers and numbers. The rest keeps the text colour.
void Lexer::prose(View s, View next, std::vector<Span>& out) {
    const auto first = skip(s, 0);
    if (first >= s.size()) return;
    auto end = s.size();
    while (space(s[end - 1])) --end;
    const View text = s.substr(first, end - first);
    if (text[0] == L'#' && (text.size() == 1 || !(asciiAlpha(text[1]) || digit(text[1])))) {
        emit(out, first, end, Kind::comment);
        return;
    }
    if (rulerChar(text, L"=-_*~+#^")) { emit(out, first, end, Kind::muted); return; }
    const View below = trimmed(next);
    if ((text.size() <= 120 && rulerChar(below, L"=-~^*+#")) ||
        (text.size() <= 60 && !View(L".,;").contains(text.back()) && capitals(text) && !capitals(below))) {
        emit(out, first, end, Kind::heading);
        return;
    }
    auto i = first;
    if (const auto bullet = bulletEnd(s, i); bullet > 0) {
        emit(out, i, bullet, Kind::property);
        i = skip(s, bullet);
    }
    if (const auto label = labelEnd(s, i); label > i) {
        emit(out, i, label, Kind::property);
        i = label;
    }
    proseText(s, i, out);
}

void Lexer::markdown(View s, View next, std::vector<Span>& out) {
    const Grammar& g = *grammar_;
    const auto i = skip(s, 0);
    const View t = s.substr(i);
    const auto underline = [](View v) {
        v = v.substr(skip(v, 0));
        return ruler(v, L'=', 1) || ruler(v, L'-', 2);
    };
    if (mode_ == Mode::fence) {
        if (t.size() >= 3 && t[0] == quote_ && t[1] == quote_ && t[2] == quote_) {
            emit(out, i, s.size(), Kind::comment);
            mode_ = Mode::none;
            inner_.reset();
        } else if (inner_) {
            inner_->line(s, out);
        } else {
            emit(out, 0, s.size(), Kind::string);
        }
        return;
    }
    if (aux_ & 1) {
        if (t.starts_with(L"---") || t.starts_with(L"...")) {
            emit(out, i, s.size(), Kind::comment);
            aux_ &= ~1u;
            inner_.reset();
        } else if (inner_) {
            inner_->line(s, out);
        }
        return;
    }
    if (!started_ && s.starts_with(L"---") && ruler(s, L'-', 3) && next.find(L':') != npos) {
        aux_ |= 1;
        inner_ = std::make_unique<Lexer>(grammarFor(".yaml"));
        emit(out, 0, s.size(), Kind::comment);
        return;
    }
    const bool paragraph = (aux_ & 2) != 0;
    aux_ &= ~2u;
    if (t.starts_with(L"```") || t.starts_with(L"~~~")) {
        mode_ = Mode::fence;
        quote_ = t[0];
        emit(out, i, s.size(), Kind::comment);
        const auto begin = skip(t, 3);
        auto end = begin;
        while (end < t.size() && (ident(t[end]) || t[end] == L'+' || t[end] == L'#' || t[end] == L'-')) ++end;
        std::string ext = ".";
        for (auto c : t.substr(begin, end - begin)) if (c < 128) ext += static_cast<char>(c);
        const Grammar& inner = grammarFor(aliased(ext));
        if (inner.flavor != Flavor::plain && inner.flavor != Flavor::markdown) inner_ = std::make_unique<Lexer>(inner);
        return;
    }
    if (t.empty()) return;
    if (g.mdx && i == 0 && (t.starts_with(L"import ") || t.starts_with(L"export "))) {
        Lexer script(grammarFor(".jsx"));
        script.line(s, out);
        return;
    }
    size_t marks = 0;
    while (marks < t.size() && t[marks] == g.heading[0] && marks < 6) ++marks;
    if (marks > 0 && marks < t.size() && t[marks] == L' ') { emit(out, i, s.size(), Kind::heading); return; }
    if (t.front() == L'>') { emit(out, i, s.size(), Kind::comment); return; }
    if (paragraph && underline(t)) { emit(out, i, s.size(), Kind::heading); return; }
    const auto visible = std::ranges::count_if(t, [](wchar_t c) { return c != L' '; });
    if (visible >= 3 && std::ranges::all_of(t, [](wchar_t c) { return c == L'-' || c == L'*' || c == L'_' || c == L' '; })) {
        emit(out, i, s.size(), Kind::comment);
        return;
    }
    const bool bullet = (t[0] == L'-' || t[0] == L'*' || t[0] == L'+') && t.size() > 1 && t[1] == L' ';
    if (!bullet && !digit(t[0]) && underline(next)) {
        emit(out, i, s.size(), Kind::heading);
        aux_ |= 2;
        return;
    }
    size_t j = i;
    if ((t[0] == L'-' || t[0] == L'*' || t[0] == L'+') && t.size() > 1 && t[1] == L' ') {
        emit(out, j, j + 1, Kind::keyword);
        j += 2;
    } else {
        size_t k = 0;
        while (k < t.size() && digit(t[k])) ++k;
        if (k > 0 && k + 1 < t.size() && (t[k] == L'.' || t[k] == L')') && t[k + 1] == L' ') {
            emit(out, j, j + k + 1, Kind::keyword);
            j += k + 2;
        }
    }
    while (j < s.size()) {
        const wchar_t c = s[j];
        if (c == L'`') {
            size_t run = 1;
            while (j + run < s.size() && s[j + run] == L'`') ++run;
            const auto end = s.find(s.substr(j, run), j + run);
            const auto stop = end == npos ? s.size() : end + run;
            emit(out, j, stop, Kind::string);
            j = stop;
            continue;
        }
        if ((c == L'*' || c == L'_') && j + 1 < s.size() && s[j + 1] == c) {
            const wchar_t pair[2]{c, c};
            const auto end = s.find(View(pair, 2), j + 2);
            if (end != npos && end > j + 2) { emit(out, j, end + 2, Kind::type); j = end + 2; continue; }
        }
        if (c == L'[') {
            const auto close = s.find(L"](", j);
            const auto paren = close == npos ? npos : s.find(L')', close);
            if (paren != npos) {
                emit(out, j, close + 1, Kind::function);
                emit(out, close + 2, paren, Kind::string);
                j = paren + 1;
                continue;
            }
        }
        if (c == L'<' && j + 1 < s.size() && (ident(s[j + 1]) || s[j + 1] == L'/' || s[j + 1] == L'!')) {
            if (const auto close = s.find(L'>', j); close != npos) { emit(out, j, close + 1, Kind::keyword); j = close + 1; continue; }
        }
        ++j;
    }
}

namespace {
// Language of an embedded <script>/<style> body from the attribute values of its opening tag.
std::string embedded(bool script, View values) {
    if (script) {
        if (has(values, L"tsx", true)) return ".tsx";
        return has(values, L"ts", true) || values.contains(L"typescript") ? ".ts" : ".js";
    }
    if (has(values, L"scss", true) || has(values, L"sass", true)) return ".scss";
    return has(values, L"less", true) ? ".less" : ".css";
}
size_t closingTag(View s, size_t from, bool script) {
    const View name = script ? L"script" : L"style";
    for (auto at = s.find(L"</", from); at != npos; at = s.find(L"</", at + 2))
        if (same(s.substr(at + 2, name.size()), name, true)) return at;
    return npos;
}
}

void Lexer::markup(View s, std::vector<Span>& out) {
    const bool sfc = grammar_->sfc;
    size_t i = 0;
    if (sfc && (aux_ & 0x40)) {
        if (ruler(s, L'-', 3)) { emit(out, 0, s.size(), Kind::comment); aux_ = 0; inner_.reset(); }
        else if (inner_) inner_->line(s, out);
        return;
    }
    if (sfc && !started_ && s.starts_with(L"---") && ruler(s, L'-', 3)) {
        aux_ = 0x40;
        inner_ = std::make_unique<Lexer>(grammarFor(".ts"));
        emit(out, 0, s.size(), Kind::comment);
        return;
    }
    while (i < s.size()) {
        if (aux_ & 0x20) {
            const bool script = (aux_ & 3) == 1;
            const auto end = closingTag(s, i, script);
            const auto stop = end == npos ? s.size() : end;
            if (inner_ && stop > i) {
                std::vector<Span> body;
                inner_->line(s.substr(i, stop - i), body);
                for (const auto& span : body) out.push_back({span.start + static_cast<uint32_t>(i), span.length, span.kind});
            }
            if (end == npos) return;
            aux_ = 0;
            inner_.reset();
            i = end;
            continue;
        }
        if (mode_ == Mode::block) {
            const auto end = s.find(L"-->", i);
            if (end == npos) { emit(out, i, s.size(), Kind::comment); return; }
            emit(out, i, end + 3, Kind::comment);
            i = end + 3;
            mode_ = Mode::none;
            continue;
        }
        if (mode_ == Mode::tag) {
            while (i < s.size() && mode_ == Mode::tag) {
                const wchar_t c = s[i];
                const bool collecting = (aux_ & 0x10) != 0;
                if (c == L'>' || (c == L'/' && i + 1 < s.size() && s[i + 1] == L'>')) {
                    const size_t length = c == L'>' ? 1 : 2;
                    emit(out, i, i + length, Kind::keyword);
                    i += length;
                    mode_ = Mode::none;
                    if (collecting) {
                        if (length == 1) {
                            aux_ = static_cast<uint8_t>((aux_ & 3) | 0x20);
                            inner_ = std::make_unique<Lexer>(grammarFor(embedded((aux_ & 3) == 1, tag_)));
                        } else {
                            aux_ = 0;
                        }
                        tag_.clear();
                    }
                }
                else if (c == L'"' || c == L'\'') {
                    const auto close = s.find(c, i + 1);
                    const auto stop = close == npos ? s.size() : close + 1;
                    emit(out, i, stop, Kind::string);
                    if (collecting) {
                        tag_ += L' ';
                        for (auto v : s.substr(i + 1, (close == npos ? s.size() : close) - i - 1)) tag_ += lowered(v);
                    }
                    i = stop;
                } else if (alpha(c) || c == L'_' || c == L':' || c == L'@' || c == L'#') {
                    size_t j = i + 1;
                    while (j < s.size() && (ident(s[j]) || s[j] == L'-' || s[j] == L':' || s[j] == L'.')) ++j;
                    emit(out, i, j, Kind::property);
                    if (collecting && (aux_ & 0x10)) { tag_ += L' '; for (auto v : s.substr(i, j - i)) tag_ += lowered(v); }
                    i = j;
                } else ++i;
            }
            continue;
        }
        const wchar_t c = s[i];
        if (c == L'<') {
            const View rest = s.substr(i);
            if (rest.starts_with(L"<!--")) {
                const auto end = s.find(L"-->", i + 4);
                if (end == npos) { emit(out, i, s.size(), Kind::comment); mode_ = Mode::block; return; }
                emit(out, i, end + 3, Kind::comment);
                i = end + 3;
            } else if (rest.starts_with(L"<?")) {
                const auto end = s.find(L"?>", i + 2);
                const auto stop = end == npos ? s.size() : end + 2;
                emit(out, i, stop, Kind::heading);
                i = stop;
            } else if (rest.starts_with(L"<![CDATA[")) {
                const auto end = s.find(L"]]>", i + 9);
                const auto stop = end == npos ? s.size() : end + 3;
                emit(out, i, stop, Kind::string);
                i = stop;
            } else {
                size_t j = i + 1;
                const bool closing = j < s.size() && s[j] == L'/';
                if (j < s.size() && (s[j] == L'/' || s[j] == L'!')) ++j;
                if (j >= s.size() || !alpha(s[j])) { ++i; continue; }
                const auto name = j;
                while (j < s.size() && (ident(s[j]) || s[j] == L':' || s[j] == L'.' || s[j] == L'-')) ++j;
                emit(out, i, j, Kind::keyword);
                if (sfc && !closing) {
                    const auto word = s.substr(name, j - name);
                    const bool script = same(word, L"script", true);
                    if (script || same(word, L"style", true)) {
                        aux_ = static_cast<uint8_t>((script ? 1 : 2) | 0x10);
                        tag_.clear();
                    }
                }
                i = j;
                mode_ = Mode::tag;
            }
            continue;
        }
        if (c == L'&') {
            const auto end = s.find(L';', i);
            if (end != npos && end - i <= 10) { emit(out, i, end + 1, Kind::number); i = end + 1; continue; }
        }
        ++i;
    }
}

void Lexer::css(View s, std::vector<Span>& out) {
    const Grammar& g = *grammar_;
    size_t i = 0;
    if (mode_ == Mode::block) {
        const auto end = s.find(g.blockClose);
        if (end == npos) { emit(out, 0, s.size(), Kind::comment); return; }
        emit(out, 0, end + g.blockClose.size(), Kind::comment);
        i = end + g.blockClose.size();
        mode_ = Mode::none;
    }
    i = skip(s, i);
    if (i >= s.size()) return;
    if (s.substr(i).starts_with(g.blockOpen) || (!g.comment1.empty() && s.substr(i).starts_with(g.comment1))) {
        code(s, i, out);
        return;
    }
    bool atRule = false;
    if (s[i] == L'@') {
        size_t j = i + 1;
        while (j < s.size() && (ident(s[j]) || s[j] == L'-')) ++j;
        emit(out, i, j, Kind::keyword);
        const auto open = s.find(L'{', j);
        if (open == npos) { code(s, j, out); return; }
        code(s.substr(0, open), j, out);
        i = open + 1;
        atRule = true;
    }
    const auto brace = s.find(L'{', i);
    const auto colon = s.find(L": ", i);
    const View text = s.substr(i);
    const auto selectors = [&](size_t from, size_t end) {
        size_t j = from;
        while (j < end) {
            const wchar_t c = s[j];
            size_t k = j + 1;
            if (c == L'.' || c == L'#') {
                while (k < end && (ident(s[k]) || s[k] == L'-')) ++k;
                emit(out, j, k, c == L'.' ? Kind::function : Kind::type);
            } else if (c == L':') {
                while (k < end && (ident(s[k]) || s[k] == L'-' || s[k] == L':')) ++k;
                emit(out, j, k, Kind::keyword);
            } else if (c == L'[') {
                const auto close = s.find(L']', j);
                k = close == npos || close >= end ? end : close + 1;
                emit(out, j, k, Kind::property);
            } else if (alpha(c)) {
                while (k < end && (ident(s[k]) || s[k] == L'-')) ++k;
                emit(out, j, k, Kind::keyword);
            }
            j = k;
        }
    };
    const bool selector = !atRule && ((brace != npos && (colon == npos || colon > brace)) ||
                          (text.ends_with(L',') && colon == npos && text.find(L';') == npos));
    if (selector) {
        const auto end = brace == npos ? s.size() : brace;
        selectors(i, end);
        if (brace == npos) return;
        i = brace + 1;
    }
    size_t j = i;
    while (j < s.size()) {
        j = skip(s, j);
        if (j >= s.size()) break;
        if (View(L"{};").contains(s[j])) { ++j; continue; }
        if (s.substr(j).starts_with(g.blockOpen)) { code(s, j, out); break; }
        const auto stop = s.find_first_of(L"{};", j);
        const auto end = stop == npos ? s.size() : stop;
        const auto spaced = s.find(L": ", j);
        if (stop != npos && s[stop] == L'{' && (spaced == npos || spaced >= stop)) {
            selectors(j, end);
            j = end;
            continue;
        }
        size_t k = j;
        while (k < end && (ident(s[k]) || s[k] == L'-' || s[k] == L'$' || s[k] == L'@')) ++k;
        const auto after = skip(s, k);
        if (k > j && after < end && s[after] == L':') { emit(out, j, k, Kind::property); j = after + 1; }
        code(s.substr(0, end), j, out);
        j = end;
    }
}

namespace {
constexpr View batchControl = L"if for else goto call exit";
constexpr View batchCondition = L"not exist defined errorlevel cmdextversion equ neq lss leq gtr geq";
constexpr View batchStops = L"&|<>()\"^%!=,;";   // ends a plain word

bool alnum(wchar_t c) { return asciiAlpha(c) || digit(c); }

// `%NAME%`, `%~dp0`, `%1`, `%*`, `%%i`, `%%~dpi` and `!NAME!`; the index where the variable ends, or `at` when none starts here.
size_t batchVariable(View s, size_t at) {
    const auto n = s.size();
    if (s[at] == L'!') {
        auto j = at + 1;
        while (j < n && j - at <= 64 && !space(s[j]) && s[j] != L'!' && s[j] != L'"' && s[j] != L'%') ++j;
        return j < n && s[j] == L'!' && j > at + 1 ? j + 1 : at;
    }
    if (s[at] != L'%' || at + 1 >= n) return at;
    auto j = at + 1;
    if (s[j] == L'%') {   // %%i in loops; any other %% is an escaped percent sign
        if (++j < n && s[j] == L'~') {
            while (++j < n && alnum(s[j])) {}
            return j > at + 3 ? j : at;
        }
        return j < n && alnum(s[j]) ? j + 1 : at;
    }
    if (digit(s[j]) || s[j] == L'*') return j + 1;
    if (s[j] == L'~') {
        while (++j < n && (asciiAlpha(s[j]) || s[j] == L'$' || s[j] == L':' || s[j] == L'_')) {}
        return j < n && digit(s[j]) ? j + 1 : at;
    }
    if (!alpha(s[j]) && s[j] != L'_') return at;
    while (j < n && j - at <= 64 && s[j] != L'%' && !space(s[j]) && s[j] != L'"') ++j;
    return j < n && s[j] == L'%' ? j + 1 : at;
}
// The end of the argument starting at `from`: quotes keep blanks and operators inside, and `^` escapes a character.
size_t batchTokenEnd(View s, size_t from, bool block) {
    bool quoted = false;
    auto j = from;
    for (; j < s.size(); ++j) {
        const wchar_t c = s[j];
        if (c == L'"') quoted = !quoted;
        else if (quoted) continue;
        else if (c == L'^') ++j;
        else if (space(c) || View(L"&|<>").contains(c) || (block && c == L')')) break;
    }
    return std::min(j, s.size());
}
size_t unquotedEquals(View t) {
    bool quoted = false;
    for (size_t j = 0; j + 1 < t.size(); ++j) {
        if (t[j] == L'"') quoted = !quoted;
        else if (!quoted && t[j] == L'=' && t[j + 1] == L'=') return j;
    }
    return npos;
}
// Where the condition of an `if` ends: `exist x`, `defined x`, `errorlevel n`, `a == b`, `a equ b`.
size_t batchConditionEnd(View s, size_t from, bool block) {
    const auto token = [&](size_t at) { return batchTokenEnd(s, at, block); };
    const auto next = [&](size_t at) { return token(skip(s, at)); };
    auto j = skip(s, from);
    if (j + 1 < s.size() && s[j] == L'/' && lowered(s[j + 1]) == L'i') j = skip(s, j + 2);
    auto end = token(j);
    if (same(s.substr(j, end - j), L"not", true)) {
        j = skip(s, end);
        end = token(j);
    }
    const View first = s.substr(j, end - j);
    if (has(L"exist defined errorlevel cmdextversion", first, true)) return next(end);
    if (const auto eq = unquotedEquals(first); eq != npos) return eq + 2 == first.size() ? next(end) : end;
    const auto second = skip(s, end);
    const auto secondEnd = token(second);
    const View op = s.substr(second, secondEnd - second);
    if (op.starts_with(L"==")) return op.size() > 2 ? secondEnd : next(secondEnd);
    return has(L"equ neq lss leq gtr geq", op, true) ? next(secondEnd) : end;
}
size_t integerEnd(View s, size_t from) {
    auto j = from;
    if (s[j] == L'0' && j + 2 < s.size() && (s[j + 1] == L'x' || s[j + 1] == L'X') && hexDigit(s[j + 2])) {
        for (j += 2; j < s.size() && hexDigit(s[j]); ++j) {}
    } else {
        while (j < s.size() && digit(s[j])) ++j;
    }
    return j;
}

// One line of a batch file. Each token is either in command position (it starts a command) or an argument.
class BatchScan {
    const Grammar& g_;
    View s_;
    std::vector<Span>& out_;
    size_t n_, i_ = 0, condEnd_ = 0;
    uint16_t depth_ = 0, setDepth_ = 0;
    uint8_t loop_ = 0;   // for: 1 head, 2 before the set, 3 inside the set, 4 before `do`
    bool command_ = true, cond_ = false;

    bool more(size_t at) const { return at < n_; }
    // `(` and `)` that belong to a command instead of a block are left to that command.
    bool endsCommand(wchar_t c) const { return View(L"&|<>").contains(c) || (c == L')' && depth_ > 0); }
    void plainWord() {
        auto j = i_ + 1;
        while (more(j) && !space(s_[j]) && !batchStops.contains(s_[j])) ++j;
        i_ = j;
    }
    void label() {
        if (i_ + 1 < n_ && (s_[i_ + 1] == L':' || space(s_[i_ + 1]))) {
            emit(out_, i_, n_, Kind::comment);
        } else {
            auto end = i_ + 1;
            while (more(end) && !space(s_[end])) ++end;
            emit(out_, i_, end, Kind::function);
            emit(out_, end, n_, Kind::comment);   // text after a label is ignored
        }
        i_ = n_;
    }
    void labelArgument() {
        const auto from = skip(s_, i_);
        if (!more(from) || View(L"%!\"&|<>()").contains(s_[from])) return;
        auto end = from + 1;
        while (more(end) && !space(s_[end]) && !View(L"&|<>()\"").contains(s_[end])) ++end;
        emit(out_, from, end, Kind::function);
        i_ = end;
    }
    void escape() {
        if (skip(s_, i_ + 1) >= n_) {
            emit(out_, i_, i_ + 1, Kind::muted);   // a line that goes on below
            ++i_;
        } else i_ += 2;
    }
    void quoted(wchar_t quote) {
        command_ = false;
        const auto close = s_.find(quote, i_ + 1);
        const auto end = close == npos ? n_ : close + 1;
        stringSpans(s_, i_, end, batchVariable, out_);
        i_ = end;
    }
    void redirect() {
        const wchar_t c = s_[i_];
        while (more(i_) && s_[i_] == c) ++i_;
        if (i_ + 1 < n_ && s_[i_] == L'&' && digit(s_[i_ + 1])) i_ += 2;   // 2>&1
    }
    void open() {
        if (loop_ == 2) { loop_ = 3; setDepth_ = 1; }
        else if (loop_ == 3) ++setDepth_;
        else { ++depth_; command_ = true; }
        ++i_;
    }
    void close() {
        if (loop_ == 3) {
            if (--setDepth_ == 0) loop_ = 4;
        } else {
            if (depth_ > 0) --depth_;
            command_ = true;   // `) else (`
        }
        ++i_;
    }
    void switchArgument() {   // /e  /c:  -v  --flag
        auto j = i_ + 1;
        if (s_[i_] == L'/') {
            while (more(j) && (alnum(s_[j]) || s_[j] == L'?')) ++j;
            if (more(j) && s_[j] == L':') ++j;
        } else {
            if (more(j) && s_[j] == L'-') ++j;
            while (more(j) && (alnum(s_[j]) || s_[j] == L'_' || s_[j] == L'-')) ++j;
        }
        emit(out_, i_, j, Kind::property);
        i_ = j;
    }
    bool numberWord() {
        if (digit(s_[i_]) && i_ + 1 < n_ && (s_[i_ + 1] == L'>' || s_[i_ + 1] == L'<')) { ++i_; return true; }   // 2>nul
        const auto end = numberEnd(s_, i_, false);
        if (end <= i_ || (more(end) && !space(s_[end]) && !batchStops.contains(s_[end]))) return false;
        emit(out_, i_, end, Kind::number);
        i_ = end;
        return true;
    }
    // `in` and `do` of a for loop, and the operators of an if condition.
    bool controlWord() {
        auto end = i_;
        while (more(end) && asciiAlpha(s_[end])) ++end;
        const bool alone = (i_ == 0 || space(s_[i_ - 1]) || s_[i_ - 1] == L')') && (!more(end) || space(s_[end]) || s_[end] == L'(');
        if (!alone) return false;
        const View w = s_.substr(i_, end - i_);
        if (loop_ == 1 && same(w, L"in", true)) loop_ = 2;
        else if (loop_ == 4 && same(w, L"do", true)) { loop_ = 0; command_ = true; }
        else if (!(cond_ && has(batchCondition, w, true))) return false;
        emit(out_, i_, end, Kind::keyword);
        i_ = end;
        return true;
    }
    void word() {
        const wchar_t c = s_[i_];
        command_ = false;
        if (c == L'%' || c == L'!') {
            if (const auto end = batchVariable(s_, i_); end > i_) {
                emit(out_, i_, end, Kind::function);
                i_ = end;
                if (more(i_) && (s_[i_] == L'\\' || s_[i_] == L'/')) plainWord();   // %TEMP%\file
                return;
            }
        } else if (asciiAlpha(c)) {
            if (controlWord()) return;
        } else if (c == L'=' && cond_ && i_ + 1 < n_ && s_[i_ + 1] == L'=') {
            emit(out_, i_, i_ + 2, Kind::keyword);
            i_ += 2;
            return;
        } else if (i_ + 1 < n_ &&
                   ((c == L'/' && (alnum(s_[i_ + 1]) || s_[i_ + 1] == L'?')) || (c == L'-' && asciiAlpha(s_[i_ + 1])))) {
            switchArgument();
            return;
        } else if (digit(c) || (c == L'-' && i_ + 1 < n_ && digit(s_[i_ + 1]))) {
            if (numberWord()) return;
        }
        plainWord();
    }
    // A word in command position: a control word, a built-in command (both coloured), or an external program.
    void commandWord() {
        auto end = i_;
        while (more(end) && asciiAlpha(s_[end])) ++end;
        const View w = s_.substr(i_, end - i_);
        const auto is = [&](View word) { return same(w, word, true); };
        const wchar_t edge = more(end) ? s_[end] : L' ';
        const bool prints = is(L"echo") || is(L"cd") || is(L"chdir");   // echo. cd..
        if (is(L"rem") && (space(edge) || View(L".:/").contains(edge))) {
            emit(out_, i_, n_, Kind::comment);
            i_ = n_;
            return;
        }
        const bool whole = space(edge) || View(L"&|<>()\"^,;=/\\:").contains(edge) || (edge == L'.' && prints);
        const bool control = whole && has(batchControl, w, true);
        command_ = false;
        if (!control && !(whole && has(g_.types, w, true))) { plainWord(); return; }
        emit(out_, i_, end, control ? Kind::keyword : Kind::type);
        i_ = end;
        if (is(L"if")) {
            cond_ = true;
            condEnd_ = batchConditionEnd(s_, end, depth_ > 0);
        } else if (is(L"for")) loop_ = 1;
        else if (is(L"else")) command_ = true;
        else if (is(L"goto")) labelArgument();
        else if (is(L"call")) {
            const auto from = skip(s_, end);
            if (more(from) && s_[from] == L':') labelArgument();
            else command_ = true;
        } else if (is(L"echo")) echoText();
        else if (is(L"set")) setArguments();
        else if (is(L"setlocal")) {
            const auto from = skip(s_, end);
            auto stop = from;
            while (more(stop) && asciiAlpha(s_[stop])) ++stop;
            if (stop > from && has(g_.literals, s_.substr(from, stop - from), true)) {
                emit(out_, from, stop, Kind::keyword);
                i_ = stop;
            }
        }
    }
    // The text of an echo: variables and quotations stand out, everything else (switches, numbers) is just text.
    void echoText() {
        const auto from = skip(s_, i_);
        auto end = from;
        while (more(end) && asciiAlpha(s_[end])) ++end;
        const auto after = skip(s_, end);
        const View w = s_.substr(from, end - from);
        if ((same(w, L"on", true) || same(w, L"off", true)) && (!more(after) || View(L"&|)<>").contains(s_[after]))) {
            emit(out_, from, end, Kind::keyword);
            i_ = end;
            return;
        }
        while (more(i_)) {
            const wchar_t c = s_[i_];
            if (c == L'"') {
                const auto close = s_.find(L'"', i_ + 1);
                const auto stop = close == npos ? n_ : close + 1;
                stringSpans(s_, i_, stop, batchVariable, out_);
                i_ = stop;
            } else if (c == L'^') escape();
            else if (endsCommand(c)) break;
            else if (const auto stop = batchVariable(s_, i_); stop > i_) {
                emit(out_, i_, stop, Kind::function);
                i_ = stop;
            } else ++i_;
        }
    }
    void setValue(size_t from, size_t to) {
        if (to <= from) return;
        const View value = s_.substr(from, to - from);
        if (std::ranges::all_of(value, digit)) emit(out_, from, to, Kind::number);
        else stringSpans(s_, from, to, batchVariable, out_);
    }
    // set NAME=value, set "NAME=value", set NAME (shows the variable), set /p NAME=prompt.
    void assignment() {
        const bool quotes = more(i_) && s_[i_] == L'"';
        const auto from = quotes ? i_ + 1 : i_;
        auto equals = from;
        while (more(equals) && s_[equals] != L'=' && !endsCommand(s_[equals]) && !(quotes && s_[equals] == L'"')) ++equals;
        auto nameEnd = equals;
        while (nameEnd > from && space(s_[nameEnd - 1])) --nameEnd;
        emit(out_, from, nameEnd, Kind::property);
        if (!more(equals) || s_[equals] != L'=') { i_ = equals; return; }
        const auto start = equals + 1;
        if (quotes) {
            const auto close = s_.find(L'"', start);
            const auto end = close == npos ? n_ : close;
            setValue(start, end);
            i_ = close == npos ? n_ : close + 1;
            return;
        }
        bool inside = false;
        auto end = start;
        for (; end < n_; ++end) {
            const wchar_t c = s_[end];
            if (c == L'"') inside = !inside;
            else if (c == L'^') ++end;
            else if (!inside && endsCommand(c)) break;
        }
        end = std::min(end, n_);
        auto last = end;
        while (last > start && space(s_[last - 1])) --last;
        setValue(start, last);
        i_ = end;
    }
    bool assigns(size_t at) const {
        at = skip(s_, at);
        if (!more(at)) return false;
        if (s_[at] == L'=') return true;
        if (View(L"+-*/%&^|").contains(s_[at])) return at + 1 < n_ && s_[at + 1] == L'=';
        return (s_[at] == L'<' || s_[at] == L'>') && at + 2 < n_ && s_[at + 1] == s_[at] && s_[at + 2] == L'=';
    }
    // set /a: numbers, variables and the names being assigned; a quote keeps `&` and `>` part of the expression.
    void expression() {
        bool inside = false;
        size_t parens = 0;
        while (more(i_)) {
            const wchar_t c = s_[i_];
            if (c == L'"') { inside = !inside; ++i_; }
            else if (!inside && View(L"&|<>").contains(c)) break;
            else if (c == L'(') { ++parens; ++i_; }
            else if (c == L')') {
                if (parens == 0 && !inside && depth_ > 0) break;
                if (parens > 0) --parens;
                ++i_;
            } else if (c == L'%' && i_ > 0 && (ident(s_[i_ - 1]) || s_[i_ - 1] == L')')) {   // modulo, doubled in batch files
                ++i_;
                if (more(i_) && s_[i_] == L'%') ++i_;
            } else if (const auto end = batchVariable(s_, i_); end > i_) {
                emit(out_, i_, end, Kind::function);
                i_ = end;
            } else if (digit(c)) {
                const auto stop = integerEnd(s_, i_);
                emit(out_, i_, stop, Kind::number);
                i_ = stop;
            } else if (alpha(c) || c == L'_') {
                auto stop = i_;
                while (more(stop) && ident(s_[stop])) ++stop;
                if (assigns(stop)) emit(out_, i_, stop, Kind::property);
                i_ = stop;
            } else ++i_;
        }
    }
    void setArguments() {
        auto from = skip(s_, i_);
        bool arithmetic = false;
        while (from + 1 < n_ && s_[from] == L'/' && View(L"aApP").contains(s_[from + 1]) &&
               (from + 2 >= n_ || space(s_[from + 2]) || s_[from + 2] == L'"')) {
            emit(out_, from, from + 2, Kind::property);
            arithmetic = arithmetic || lowered(s_[from + 1]) == L'a';
            from = skip(s_, from + 2);
        }
        i_ = from;
        if (arithmetic) expression();
        else assignment();
    }

public:
    BatchScan(const Grammar& grammar, View s, std::vector<Span>& out) : g_(grammar), s_(s), out_(out), n_(s.size()) {}
    void run() {
        i_ = skip(s_, 0);
        if (more(i_) && s_[i_] == L':') { label(); return; }
        while (more(i_)) {
            if (cond_ && i_ >= condEnd_) { cond_ = false; command_ = true; }
            const wchar_t c = s_[i_];
            if (space(c)) ++i_;
            else if (c == L'&' || c == L'|') {
                command_ = true;
                while (more(i_) && s_[i_] == c) ++i_;
            } else if (c == L'@' && command_) {
                emit(out_, i_, i_ + 1, Kind::keyword);
                ++i_;
            } else if (c == L'(') open();
            else if (c == L')') close();
            else if (c == L'<' || c == L'>') redirect();
            else if (c == L'^') escape();
            else if (c == L':' && command_ && s_.substr(i_).starts_with(L"::")) {
                emit(out_, i_, n_, Kind::comment);
                i_ = n_;
            } else if (c == L'"' || (loop_ == 3 && (c == L'\'' || c == L'`'))) quoted(c);
            else if (command_ && asciiAlpha(c)) commandWord();
            else word();
        }
    }
};
}

// Batch files: labels, comments, control flow, built-in commands, variables, switches and the arguments of set and echo.
void Lexer::batch(View s, std::vector<Span>& out) { BatchScan(*grammar_, s, out).run(); }

// GNU as (`.s`) and NASM/MASM (`.asm`): labels, directives, mnemonics, registers, immediates, several comment styles.
void Lexer::assembly(View s, std::vector<Span>& out) {
    const bool gnu = grammar_->assembly == 1;
    size_t i = 0;
    if (mode_ == Mode::block) {
        const auto end = s.find(L"*/");
        emit(out, 0, end == npos ? s.size() : end + 2, Kind::comment);
        if (end == npos) return;
        i = end + 2;
        mode_ = Mode::none;
    }
    const auto first = skip(s, i);
    bool statement = true;
    while (i < s.size()) {
        const wchar_t c = s[i];
        if (space(c)) { ++i; continue; }
        const View rest = s.substr(i);
        if (gnu && rest.starts_with(L"/*")) {
            const auto end = s.find(L"*/", i + 2);
            emit(out, i, end == npos ? s.size() : end + 2, Kind::comment);
            if (end == npos) { mode_ = Mode::block; return; }
            i = end + 2;
            continue;
        }
        if (c == L';' || (gnu && rest.starts_with(L"//"))) { emit(out, i, s.size(), Kind::comment); return; }
        if (gnu && c == L'#') {
            size_t j = i + 1;
            if (i == first) {
                while (j < s.size() && alpha(s[j])) ++j;
                if (has(L"include define undef if ifdef ifndef else elif endif pragma error warning line",
                        s.substr(i + 1, j - i - 1), false)) {
                    emit(out, i, j, Kind::keyword);
                    i = j;
                    continue;
                }
                emit(out, i, s.size(), Kind::comment);
                return;
            }
            if (j >= s.size() || space(s[j])) { emit(out, i, s.size(), Kind::comment); return; }
            while (j < s.size() && (ident(s[j]) || s[j] == L'-')) ++j;
            emit(out, i, j, Kind::number);
            i = j;
            continue;
        }
        if (gnu && c == L'@') {
            size_t back = i;
            while (back > 0 && space(s[back - 1])) --back;
            if (!(back > 0 && s[back - 1] == L',' && i + 1 < s.size() && alpha(s[i + 1]))) {
                emit(out, i, s.size(), Kind::comment);
                return;
            }
            size_t j = i + 1;
            while (j < s.size() && ident(s[j])) ++j;
            emit(out, i, j, Kind::property);
            i = j;
            continue;
        }
        if (c == L'"' || c == L'\'') {
            size_t j = i + 1;
            while (j < s.size() && s[j] != c) j += s[j] == L'\\' && gnu ? 2 : 1;
            j = std::min(j + 1, s.size());
            emit(out, i, j, Kind::string);
            i = j;
            continue;
        }
        if (c == L'%') {
            size_t j = i + 1;
            while (j < s.size() && (ident(s[j]) || s[j] == L'$')) ++j;
            if (j > i + 1) {
                const bool directive = !gnu && i == first && alpha(s[i + 1]);
                emit(out, i, j, directive ? Kind::keyword : gnu ? Kind::type : Kind::number);
                statement = false;
                i = j;
                continue;
            }
        }
        if (c == L'$') {
            size_t j = i + 1;
            if (gnu) {
                if (j < s.size() && s[j] == L'-') ++j;
                while (j < s.size() && (ident(s[j]) || s[j] == L'.')) ++j;
            } else {
                while (j < s.size() && s[j] == L'$') ++j;
            }
            emit(out, i, j, Kind::number);
            statement = false;
            i = j;
            continue;
        }
        if (digit(c)) {
            size_t j = i + 1;
            while (j < s.size() && (ident(s[j]) || s[j] == L'.')) ++j;
            const bool local = gnu && j < s.size() && s[j] == L':' &&
                               std::ranges::all_of(s.substr(i, j - i), digit);
            emit(out, i, j, local ? Kind::function : Kind::number);
            if (!local) statement = false;
            i = j;
            continue;
        }
        if (alpha(c) || c == L'_' || c == L'.' || c == L'?') {
            size_t j = i + 1;
            while (j < s.size() && (ident(s[j]) || s[j] == L'.' || s[j] == L'$' || s[j] == L'?' ||
                   (s[j] == L'@' && j + 1 < s.size() && alpha(s[j + 1])))) ++j;
            const View word = s.substr(i, j - i);
            const auto after = skip(s, j);
            const bool label = after < s.size() && s[after] == L':' && !(after + 1 < s.size() && s[after + 1] == L':');
            Kind kind = Kind::plain;
            if (label) {
                kind = Kind::function;
            } else if (statement) {
                if (gnu) {
                    kind = word.front() == L'.' ? Kind::property : Kind::keyword;
                } else {
                    auto end = after;
                    while (end < s.size() && ident(s[end])) ++end;
                    const bool named = end > after && !has(asmPseudo, word, true) &&
                                       has(asmPseudo, s.substr(after, end - after), true);
                    kind = named ? Kind::function : Kind::keyword;
                }
                if (after < s.size() && s[after] == L'=' && gnu) kind = Kind::property;
                statement = has(asmPrefix, word, true);
            } else if (registerName(word) || has(asmSizes, word, true)) {
                kind = Kind::type;
            } else if (has(asmPseudo, word, true)) {
                kind = Kind::keyword;
            }
            emit(out, i, j, kind);
            i = j;
            continue;
        }
        ++i;
    }
}

namespace {
// Helpers of the lightweight markup lexers below.
bool balanced(View s, size_t from, wchar_t mark, size_t& end) {
    end = s.find(mark, from + 1);
    return end != npos && end > from + 1 && !space(s[from + 1]) && !space(s[end - 1]);
}
bool boundaryAt(View s, size_t i) {
    return i == 0 || space(s[i - 1]) || View(L"(-\"'{,:;").contains(s[i - 1]);
}
// `12:34`, `1:02:03.500` or `00:01:02,500`; returns the end of the clock or `from`.
size_t clockEnd(View s, size_t from) {
    size_t i = from;
    const auto digits = [&](size_t least) {
        const auto begin = i;
        while (i < s.size() && digit(s[i])) ++i;
        return i - begin >= least;
    };
    if (!digits(1) || i >= s.size() || s[i] != L':') return from;
    ++i;
    if (!digits(2)) return from;
    if (i < s.size() && s[i] == L':') {
        ++i;
        if (!digits(2)) return from;
    }
    if (i < s.size() && (s[i] == L'.' || s[i] == L',') && i + 1 < s.size() && digit(s[i + 1])) {
        ++i;
        digits(1);
    }
    return i;
}
}

void Lexer::org(View s, std::vector<Span>& out) {
    const auto i = skip(s, 0);
    View t = s.substr(i);
    while (!t.empty() && space(t.back())) t.remove_suffix(1);
    if (mode_ == Mode::text) {
        if (t.size() >= 6 && same(t.substr(0, 6), L"#+end_", true)) {
            emit(out, i, i + t.size(), Kind::keyword);
            mode_ = Mode::none;
            inner_.reset();
            tag_.clear();
        } else if (inner_) {
            inner_->line(s, out);
        } else {
            emit(out, 0, s.size(), tag_ == L"comment" ? Kind::comment : Kind::string);
        }
        return;
    }
    if (t.empty()) return;
    const auto drawer = t.size() > 2 && t.front() == L':' && t.back() == L':' && t.find(L' ') == npos;
    if (aux_ & 1) {
        if (same(t, L":end:", true)) { emit(out, i, i + t.size(), Kind::keyword); aux_ = 0; return; }
        const auto close = t.front() == L':' ? t.find(L':', 1) : npos;
        if (close != npos) {
            emit(out, i, i + close + 1, Kind::property);
            emit(out, i + close + 1, s.size(), Kind::string);
        } else {
            emit(out, i, s.size(), Kind::string);
        }
        return;
    }
    if (t.starts_with(L"#+")) {
        size_t n = 2;
        while (n < t.size() && !space(t[n]) && t[n] != L':') ++n;
        const View word = t.substr(2, n - 2);
        if (word.size() > 6 && same(word.substr(0, 6), L"begin_", true)) {
            tag_.clear();
            for (auto c : word.substr(6)) tag_ += lowered(c);
            mode_ = Mode::text;
            emit(out, i, i + n, Kind::keyword);
            const auto lang = skip(s, i + n);
            auto end = lang;
            while (end < s.size() && !space(s[end])) ++end;
            emit(out, lang, end, Kind::type);
            emit(out, end, s.size(), Kind::property);
            if (tag_ == L"src" && end > lang) {
                std::string ext = ".";
                for (auto c : s.substr(lang, end - lang)) if (c < 128) ext += static_cast<char>(c);
                const Grammar& inner = grammarFor(aliased(ext));
                if (inner.flavor != Flavor::plain && inner.flavor != Flavor::org) inner_ = std::make_unique<Lexer>(inner);
            }
            return;
        }
        const auto stop = n < t.size() && t[n] == L':' ? n + 1 : n;
        emit(out, i, i + stop, Kind::keyword);
        emit(out, i + stop, s.size(), Kind::string);
        return;
    }
    if (t.front() == L'#' && (t.size() == 1 || t[1] == L' ')) { emit(out, i, s.size(), Kind::comment); return; }
    if (drawer) { emit(out, i, i + t.size(), Kind::keyword); aux_ |= 1; return; }
    if (i == 0 && t.front() == L'*') {
        size_t n = 0;
        while (n < t.size() && t[n] == L'*') ++n;
        if (n < t.size() && t[n] == L' ') {
            emit(out, 0, n + 1, Kind::heading);
            size_t j = skip(t, n);
            auto word = j;
            while (word < t.size() && upper(t[word])) ++word;
            const View state = t.substr(j, word - j);
            if (word < t.size() && space(t[word]) && !state.empty()) {
                const bool open = has(L"TODO NEXT WAITING HOLD STARTED", state, false);
                if (open || has(L"DONE CANCELLED CANCELED", state, false)) {
                    emit(out, j, word, open ? Kind::removed : Kind::added);
                    j = skip(t, word);
                }
            }
            if (t.substr(j).starts_with(L"[#") && j + 4 <= t.size() && t[j + 3] == L']') {
                emit(out, j, j + 4, Kind::number);
                j = skip(t, j + 4);
            }
            auto tags = npos;
            if (const auto gap = t.rfind(L' '); gap != npos && gap >= j) {
                const View last = t.substr(gap + 1);
                if (last.size() > 2 && last.front() == L':' && last.back() == L':') tags = gap + 1;
            }
            emit(out, j, tags == npos ? t.size() : tags, Kind::heading);
            if (tags != npos) emit(out, tags, t.size(), Kind::type);
            return;
        }
    }
    if (t.size() >= 5 && ruler(t, L'-', 5)) { emit(out, i, s.size(), Kind::comment); return; }
    size_t j = i;
    if (t.front() == L'|') {
        if (t.size() > 1 && (t[1] == L'-' || t[1] == L'+')) { emit(out, i, s.size(), Kind::comment); return; }
        for (size_t k = i; k < s.size(); ++k) if (s[k] == L'|') emit(out, k, k + 1, Kind::property);
        j = i;
    } else if (t.size() > 1 && (t[0] == L'-' || t[0] == L'+' || (t[0] == L'*' && i > 0)) && t[1] == L' ') {
        emit(out, i, i + 1, Kind::keyword);
        j = skip(s, i + 2);
    } else {
        size_t k = 0;
        while (k < t.size() && digit(t[k])) ++k;
        if (k > 0 && k + 1 < t.size() && (t[k] == L'.' || t[k] == L')') && t[k + 1] == L' ') {
            emit(out, i, i + k + 1, Kind::keyword);
            j = skip(s, i + k + 2);
        }
    }
    if (j > i && s.substr(j).starts_with(L"[") && j + 2 < s.size() && s[j + 2] == L']' && View(L" X-").contains(s[j + 1])) {
        emit(out, j, j + 3, Kind::number);
        j += 3;
    }
    while (j < s.size()) {
        const wchar_t c = s[j];
        size_t end = 0;
        if (c == L'[' && j + 1 < s.size() && s[j + 1] == L'[') {
            const auto close = s.find(L"]]", j + 2);
            const auto stop = close == npos ? s.size() : close + 2;
            emit(out, j, stop, Kind::function);
            j = stop;
            continue;
        }
        if ((c == L'<' || c == L'[') && j + 5 < s.size() && digit(s[j + 1]) && digit(s[j + 4]) && s[j + 5] == L'-') {
            const auto close = s.find(c == L'<' ? L'>' : L']', j + 1);
            if (close != npos) { emit(out, j, close + 1, Kind::number); j = close + 1; continue; }
        }
        if ((c == L'=' || c == L'~') && boundaryAt(s, j) && balanced(s, j, c, end)) {
            emit(out, j, end + 1, Kind::string);
            j = end + 1;
            continue;
        }
        if (c == L'*' && boundaryAt(s, j) && balanced(s, j, c, end)) {
            emit(out, j, end + 1, Kind::type);
            j = end + 1;
            continue;
        }
        if (upper(c) && boundaryAt(s, j)) {
            size_t k = j;
            while (k < s.size() && upper(s[k])) ++k;
            if (k < s.size() && s[k] == L':' && has(L"SCHEDULED DEADLINE CLOSED", s.substr(j, k - j), false)) {
                emit(out, j, k + 1, Kind::keyword);
                j = k + 1;
                continue;
            }
        }
        ++j;
    }
}

void Lexer::rst(View s, View next, std::vector<Span>& out) {
    const auto i = skip(s, 0);
    View t = s.substr(i);
    while (!t.empty() && space(t.back())) t.remove_suffix(1);
    const auto adornment = [](View v) {
        v = v.substr(skip(v, 0));
        return v.size() >= 3 && !alpha(v[0]) && !digit(v[0]) && ruler(v, v[0], 3);
    };
    const auto inlineText = [&](size_t j) {
        while (j < s.size()) {
            const wchar_t c = s[j];
            if (c == L'`' && j + 1 < s.size() && s[j + 1] == L'`') {
                const auto close = s.find(L"``", j + 2);
                const auto stop = close == npos ? s.size() : close + 2;
                emit(out, j, stop, Kind::string);
                j = stop;
            } else if (c == L'*' && j + 1 < s.size() && s[j + 1] == L'*') {
                const auto close = s.find(L"**", j + 2);
                if (close == npos) { j += 2; continue; }
                emit(out, j, close + 2, Kind::type);
                j = close + 2;
            } else if (c == L':' && j + 1 < s.size() && alpha(s[j + 1]) && boundaryAt(s, j)) {
                size_t k = j + 1;
                while (k < s.size() && (ident(s[k]) || s[k] == L':' || s[k] == L'-')) ++k;
                if (k < s.size() && s[k - 1] == L':' && s[k] == L'`') {
                    const auto close = s.find(L'`', k + 1);
                    const auto stop = close == npos ? s.size() : close + 1;
                    emit(out, j, k, Kind::property);
                    emit(out, k, stop, Kind::string);
                    j = stop;
                } else ++j;
            } else if (c == L'`' && boundaryAt(s, j)) {
                const auto close = s.find(L'`', j + 1);
                if (close == npos || close == j + 1) { ++j; continue; }
                auto stop = close + 1;
                if (stop < s.size() && s[stop] == L'_') ++stop;
                if (stop < s.size() && s[stop] == L'_') ++stop;
                emit(out, j, stop, Kind::function);
                j = stop;
            } else ++j;
        }
    };
    if (mode_ == Mode::text) {
        if (t.empty()) { aux_ &= ~1u; return; }
        if (i > static_cast<size_t>(depth_)) {
            if ((aux_ & 1) && t.front() == L':') {
                const auto close = t.find(L':', 1);
                if (close != npos) emit(out, i, i + close + 1, Kind::property);
                return;
            }
            aux_ &= ~1u;
            if (inner_) inner_->line(s, out);
            else emit(out, i, s.size(), Kind::string);
            return;
        }
        mode_ = Mode::none;
        inner_.reset();
        aux_ &= ~1u;
    }
    if (t.empty()) return;
    if (t.starts_with(L"..") && (t.size() == 2 || t[2] == L' ')) {
        const auto body = skip(t, 2);
        size_t n = body;
        while (n < t.size() && (ident(t[n]) || t[n] == L'-' || t[n] == L'+' || t[n] == L'.')) ++n;
        if (n > body && t.substr(n).starts_with(L"::")) {
            emit(out, i, i + n + 2, Kind::keyword);
            const auto args = skip(t, n + 2);
            emit(out, i + args, i + t.size(), Kind::string);
            const View name = t.substr(body, n - body);
            const bool source = has(L"code-block sourcecode code highlight", name, true);
            if (source || has(L"parsed-literal literalinclude math raw", name, true)) {
                mode_ = Mode::text;
                depth_ = static_cast<uint16_t>(std::min<size_t>(i, 1000));
                aux_ |= 1;
                inner_.reset();
                if (source && args < t.size()) {
                    auto end = args;
                    while (end < t.size() && !space(t[end])) ++end;
                    std::string ext = ".";
                    for (auto c : t.substr(args, end - args)) if (c < 128) ext += static_cast<char>(c);
                    const Grammar& inner = grammarFor(aliased(ext));
                    if (inner.flavor != Flavor::plain && inner.flavor != Flavor::rst) inner_ = std::make_unique<Lexer>(inner);
                }
            }
            return;
        }
        if (body < t.size() && t[body] == L'_') {
            emit(out, i, i + 2, Kind::keyword);
            const auto colon = t.find(L':', body);
            emit(out, i + body, colon == npos ? i + t.size() : i + colon + 1, Kind::function);
            if (colon != npos) emit(out, i + colon + 1, i + t.size(), Kind::string);
            return;
        }
        emit(out, i, i + t.size(), Kind::comment);
        return;
    }
    if (adornment(t)) {
        if (aux_ & 2) { aux_ &= ~2u; emit(out, i, s.size(), Kind::heading); return; }
        if (skip(next, 0) < next.size() && !adornment(next)) { emit(out, i, s.size(), Kind::heading); return; }
        emit(out, i, s.size(), Kind::comment);
        return;
    }
    if (adornment(next) && !(t.front() == L'-' && t.size() > 1 && t[1] == L' ')) {
        aux_ |= 2;
        emit(out, i, s.size(), Kind::heading);
        return;
    }
    size_t j = i;
    if (t.front() == L':' && t.size() > 1 && t[1] != L' ') {
        const auto close = t.find(L':', 1);
        if (close != npos && (close + 1 == t.size() || space(t[close + 1]))) {
            emit(out, i, i + close + 1, Kind::property);
            j = i + close + 1;
        }
    } else if (t.size() > 1 && View(L"-*+").contains(t[0]) && t[1] == L' ') {
        emit(out, i, i + 1, Kind::keyword);
        j = skip(s, i + 2);
    } else {
        size_t k = 0;
        while (k < t.size() && digit(t[k])) ++k;
        if (t.front() == L'#') k = 1;
        if (k > 0 && k + 1 < t.size() && (t[k] == L'.' || t[k] == L')') && t[k + 1] == L' ') {
            emit(out, i, i + k + 1, Kind::keyword);
            j = skip(s, i + k + 2);
        }
    }
    inlineText(j);
    if (t.ends_with(L"::")) {
        mode_ = Mode::text;
        depth_ = static_cast<uint16_t>(std::min<size_t>(i, 1000));
        aux_ &= ~1u;
        inner_.reset();
    }
}

void Lexer::adoc(View s, std::vector<Span>& out) {
    const auto i = skip(s, 0);
    View t = s.substr(i);
    while (!t.empty() && space(t.back())) t.remove_suffix(1);
    if (mode_ == Mode::text) {
        if (t == tag_) {
            emit(out, i, i + t.size(), Kind::keyword);
            mode_ = Mode::none;
            inner_.reset();
            tag_.clear();
        } else if (inner_) {
            inner_->line(s, out);
        } else {
            emit(out, 0, s.size(), tag_.front() == L'/' ? Kind::comment : Kind::string);
        }
        return;
    }
    if (t.empty()) return;
    if (t.size() >= 4 && View(L"-./+=*_").contains(t[0]) && ruler(t, t[0], 4)) {
        emit(out, i, i + t.size(), Kind::keyword);
        if (View(L"-./+").contains(t[0])) {
            mode_ = Mode::text;
            tag_.assign(t);
            if (t[0] != L'-') inner_.reset();
        } else {
            inner_.reset();
        }
        return;
    }
    if (t.starts_with(L"|===") || t.starts_with(L"!===")) { emit(out, i, i + t.size(), Kind::keyword); return; }
    if (t.starts_with(L"//")) { emit(out, i, s.size(), Kind::comment); return; }
    if (t.front() == L'=' && i == 0) {
        size_t n = 0;
        while (n < t.size() && t[n] == L'=') ++n;
        if (n <= 6 && n < t.size() && t[n] == L' ') { emit(out, 0, s.size(), Kind::heading); return; }
    }
    if (t.front() == L':' && t.size() > 2 && t.find(L':', 1) != npos) {
        const auto close = t.find(L':', 1);
        emit(out, i, i + close + 1, Kind::property);
        emit(out, i + close + 1, s.size(), Kind::string);
        return;
    }
    if (t.front() == L'[' && t.back() == L']') {
        emit(out, i, i + t.size(), Kind::function);
        inner_.reset();
        const auto comma = t.find(L',');
        if (comma != npos && (t.starts_with(L"[source") || t.starts_with(L"[listing"))) {
            auto begin = skip(t, comma + 1);
            auto end = begin;
            while (end < t.size() && t[end] != L',' && t[end] != L']' && !space(t[end])) ++end;
            std::string ext = ".";
            for (auto c : t.substr(begin, end - begin)) if (c < 128) ext += static_cast<char>(c);
            const Grammar& inner = grammarFor(aliased(ext));
            if (inner.flavor != Flavor::plain && inner.flavor != Flavor::adoc) inner_ = std::make_unique<Lexer>(inner);
        }
        return;
    }
    if (t.front() == L'.' && t.size() > 1 && alpha(t[1])) { emit(out, i, s.size(), Kind::type); return; }
    size_t j = i;
    size_t word = 0;
    while (word < t.size() && alpha(t[word])) ++word;
    if (word > 0 && word + 1 < t.size() && t[word] == L':' && t[word + 1] == L':') {
        emit(out, i, i + word + 2, Kind::keyword);
        const auto open = t.find(L'[', word + 2);
        emit(out, i + word + 2, open == npos ? i + t.size() : i + open, Kind::string);
        if (open != npos) emit(out, i + open, i + t.size(), Kind::function);
        return;
    }
    if (word > 0 && word + 1 < t.size() && t[word] == L':' && t[word + 1] == L' ' &&
        has(L"NOTE TIP IMPORTANT WARNING CAUTION", t.substr(0, word), false)) {
        emit(out, i, i + word + 1, Kind::keyword);
        j = i + word + 1;
    } else {
        size_t k = 0;
        while (k < t.size() && (t[k] == L'*' || t[k] == L'-' || t[k] == L'.')) ++k;
        if (k > 0 && k < t.size() && t[k] == L' ') {
            emit(out, i, i + k, Kind::keyword);
            j = skip(s, i + k);
        } else if (t.front() == L'<' && t.find(L'>') != npos && digit(t[1])) {
            const auto close = t.find(L'>');
            emit(out, i, i + close + 1, Kind::number);
            j = i + close + 1;
        }
    }
    while (j < s.size()) {
        const wchar_t c = s[j];
        size_t end = 0;
        if (c == L'<' && s.substr(j).starts_with(L"<<")) {
            const auto close = s.find(L">>", j + 2);
            if (close != npos) { emit(out, j, close + 2, Kind::function); j = close + 2; continue; }
        }
        if (c == L'{' && j + 1 < s.size() && alpha(s[j + 1])) {
            const auto close = s.find(L'}', j);
            if (close != npos) { emit(out, j, close + 1, Kind::property); j = close + 1; continue; }
        }
        if (c == L'`' && balanced(s, j, c, end)) { emit(out, j, end + 1, Kind::string); j = end + 1; continue; }
        if (c == L'*' && boundaryAt(s, j) && balanced(s, j, c, end)) { emit(out, j, end + 1, Kind::type); j = end + 1; continue; }
        ++j;
    }
}

void Lexer::latex(View s, std::vector<Span>& out) {
    size_t i = 0;
    const auto group = [&](size_t at) {
        // Braced argument (after an optional `[...]`) starting at `at`; returns {open, close} or {npos, npos}.
        auto open = skip(s, at);
        if (open < s.size() && s[open] == L'[') {
            const auto close = s.find(L']', open);
            if (close == npos) return std::pair{npos, npos};
            open = skip(s, close + 1);
        }
        if (open >= s.size() || s[open] != L'{') return std::pair{npos, npos};
        int level = 0;
        for (size_t k = open; k < s.size(); ++k) {
            if (s[k] == L'\\') { ++k; continue; }
            if (s[k] == L'{') ++level;
            else if (s[k] == L'}' && --level == 0) return std::pair{open, k};
        }
        return std::pair{open, s.size()};
    };
    while (i < s.size()) {
        if (mode_ == Mode::text) {
            const auto end = s.find(tag_, i);
            emit(out, i, end == npos ? s.size() : end, aux_ == 1 ? Kind::comment : Kind::string);
            if (end == npos) return;
            i = end;
            mode_ = Mode::none;
            tag_.clear();
            aux_ = 0;
            continue;
        }
        const wchar_t c = s[i];
        if (c == L'%') { emit(out, i, s.size(), Kind::comment); return; }
        if (c == L'$') {
            const size_t length = i + 1 < s.size() && s[i + 1] == L'$' ? 2 : 1;
            const auto close = s.find(length == 2 ? L"$$" : L"$", i + length);
            if (close != npos) { emit(out, i, close + length, Kind::number); i = close + length; continue; }
            ++i;
            continue;
        }
        if (c != L'\\') { ++i; continue; }
        size_t j = i + 1;
        if (j < s.size() && alpha(s[j])) {
            while (j < s.size() && alpha(s[j])) ++j;
        } else {
            j = std::min(j + 1, s.size());
        }
        const View name = s.substr(i + 1, j - i - 1);
        if (j < s.size() && s[j] == L'*') ++j;
        emit(out, i, j, Kind::keyword);
        i = j;
        if (name == L"verb" && i < s.size()) {
            const auto close = s.find(s[i], i + 1);
            const auto stop = close == npos ? s.size() : close + 1;
            emit(out, i, stop, Kind::string);
            i = stop;
            continue;
        }
        const bool environment = name == L"begin" || name == L"end";
        const bool heading = has(L"part chapter section subsection subsubsection paragraph subparagraph title author "
                                 L"caption", name, false);
        const bool text = has(L"usepackage documentclass input include includegraphics label ref eqref cite citep "
                              L"citet bibliography bibliographystyle url href RequirePackage newcommand "
                              L"renewcommand", name, false);
        if (!environment && !heading && !text) continue;
        const auto [open, close] = group(i);
        if (open == npos) continue;
        const auto inner = std::min(close, s.size());
        emit(out, open + 1, inner, environment ? Kind::type : heading ? Kind::heading : Kind::string);
        i = close == s.size() ? s.size() : close + 1;
        if (name == L"begin" && has(L"verbatim verbatim* Verbatim lstlisting minted comment alltt", s.substr(open + 1, inner - open - 1), false)) {
            const auto env = s.substr(open + 1, inner - open - 1);
            tag_.assign(L"\\end{");
            tag_.append(env);
            tag_ += L'}';
            mode_ = Mode::text;
            aux_ = env == L"comment" ? 1 : 0;
        }
    }
}

void Lexer::bibtex(View s, std::vector<Span>& out) {
    enum : uint8_t { outside, key, field, value };
    size_t i = 0;
    while (i < s.size()) {
        const wchar_t c = s[i];
        if (aux_ == outside) {
            if (c == L'@') {
                size_t j = i + 1;
                while (j < s.size() && alpha(s[j])) ++j;
                emit(out, i, j, Kind::keyword);
                const auto open = skip(s, j);
                i = j;
                if (open < s.size() && (s[open] == L'{' || s[open] == L'(')) {
                    aux_ = key;
                    depth_ = 1;
                    i = open + 1;
                }
                continue;
            }
            const auto at = s.find(L'@', i);
            const auto stop = at == npos ? s.size() : at;
            if (skip(s, i) < stop) emit(out, i, stop, Kind::comment);
            i = stop;
            continue;
        }
        if (aux_ == key) {
            size_t j = i;
            while (j < s.size() && s[j] != L',' && s[j] != L'}') ++j;
            auto begin = skip(s, i);
            auto end = j;
            while (end > begin && space(s[end - 1])) --end;
            emit(out, begin, end, Kind::type);
            i = j;
            if (i < s.size()) { aux_ = s[i] == L',' ? field : outside; ++i; }
            continue;
        }
        if (aux_ == field) {
            if (space(c) || c == L',') { ++i; continue; }
            if (c == L'}') { aux_ = outside; depth_ = 0; ++i; continue; }
            size_t j = i;
            while (j < s.size() && (ident(s[j]) || s[j] == L'-' || s[j] == L':' || s[j] == L'.')) ++j;
            if (j == i) { ++i; continue; }
            emit(out, i, j, Kind::property);
            aux_ = value;
            quote_ = 0;
            i = j;
            continue;
        }
        const bool inside = depth_ > 1 || quote_ == L'"';
        size_t j = i;
        if (!inside) {
            if (space(c) || c == L'=' || c == L'#') { ++i; continue; }
            if (c == L',') { aux_ = field; ++i; continue; }
            if (c == L'}' || c == L')') { aux_ = outside; depth_ = 0; ++i; continue; }
            if (c == L'{') { ++depth_; ++j; }
            else if (c == L'"') { quote_ = L'"'; ++j; }
            else {
                while (j < s.size() && !space(s[j]) && s[j] != L',' && s[j] != L'}' && s[j] != L'#') ++j;
                emit(out, i, j, digit(c) ? Kind::number : Kind::function);
                i = j;
                continue;
            }
        }
        for (; j < s.size(); ++j) {
            const wchar_t d = s[j];
            if (d == L'{') ++depth_;
            else if (d == L'}') {
                if (depth_ > 1) --depth_;
                if (depth_ == 1 && quote_ != L'"') { ++j; break; }
            } else if (d == L'"' && quote_ == L'"' && depth_ == 1) {
                quote_ = 0;
                ++j;
                break;
            }
        }
        j = std::min(j, s.size());
        emit(out, i, j, Kind::string);
        i = j;
    }
}

namespace {
void subtitleLine(View s, std::vector<Span>& out) {
    const auto i = skip(s, 0);
    if (i >= s.size()) return;
    const View t = s.substr(i);
    if (t.starts_with(L"WEBVTT")) { emit(out, i, s.size(), Kind::heading); return; }
    if (t.starts_with(L"NOTE") || t.front() == L';') { emit(out, i, s.size(), Kind::comment); return; }
    if (t.contains(L"-->")) { emit(out, i, s.size(), Kind::number); return; }
    if (std::ranges::all_of(t, digit)) { emit(out, i, s.size(), Kind::comment); return; }
    size_t j = i;
    if (t.front() == L'[') {
        const auto close = t.find(L']');
        if (close == npos) return;
        const View tag = t.substr(1, close - 1);
        if (!tag.empty() && clockEnd(tag, 0) == tag.size()) {
            emit(out, i, i + close + 1, Kind::number);
            j = i + close + 1;
        } else if (!tag.empty() && alpha(tag[0]) && tag.find(L':') != npos) {
            emit(out, i, i + close + 1, Kind::property);
            emit(out, i + close + 1, s.size(), Kind::string);
            return;
        } else {
            emit(out, i, s.size(), Kind::heading);
            return;
        }
    } else if (t.front() == L'{') {
        while (j < s.size() && s[j] == L'{') {
            const auto close = s.find(L'}', j);
            if (close == npos || close == j + 1 || !std::ranges::all_of(s.substr(j + 1, close - j - 1), digit)) break;
            emit(out, j, close + 1, Kind::number);
            j = close + 1;
        }
    } else if (upper(t.front())) {
        size_t k = 0;
        while (k < t.size() && (alpha(t[k]) || digit(t[k]))) ++k;
        if (k < t.size() && t[k] == L':' && k <= 16) {
            emit(out, i, i + k + 1, Kind::property);
            j = i + k + 1;
        }
    }
    while (j < s.size()) {
        const wchar_t c = s[j];
        if (c == L'{' || c == L'<') {
            const auto close = s.find(c == L'{' ? L'}' : L'>', j);
            if (close != npos) {
                const View inner = s.substr(j + 1, close - j - 1);
                const bool stamp = c == L'<' && !inner.empty() && digit(inner[0]) && clockEnd(inner, 0) == inner.size();
                emit(out, j, close + 1, stamp ? Kind::number : c == L'{' ? Kind::function : Kind::keyword);
                j = close + 1;
                continue;
            }
        } else if (c == L'\\' && j + 1 < s.size() && View(L"Nnh").contains(s[j + 1])) {
            emit(out, j, j + 2, Kind::keyword);
            j += 2;
            continue;
        } else if (digit(c) && (j == 0 || !ident(s[j - 1]))) {
            if (const auto end = clockEnd(s, j); end > j) { emit(out, j, end, Kind::number); j = end; continue; }
        }
        ++j;
    }
}

bool anyOpener(View list, View s) {
    for (size_t i = 0; i < list.size();) {
        if (list[i] == L' ') { ++i; continue; }
        const auto end = std::min(list.find(L' ', i), list.size());
        const View item = list.substr(i, end - i);
        if (const auto bar = item.find(L'|'); bar != npos && bar > 0 && s.contains(item.substr(0, bar))) return true;
        i = end;
    }
    return false;
}
}

bool Lexer::opens(View s, View next) const {
    const Grammar& g = *grammar_;
    View t = s.substr(skip(s, 0));
    while (!t.empty() && space(t.back())) t.remove_suffix(1);
    const View n = next.substr(skip(next, 0));
    switch (g.flavor) {
    case Flavor::plain: case Flavor::yaml: case Flavor::ini: case Flavor::diff: case Flavor::subtitle:
    case Flavor::batch: case Flavor::rdp: case Flavor::reg: case Flavor::prose:
        return false;
    case Flavor::code:
        if (g.assembly) return g.assembly == 1 && s.contains(L"/*");
        return (!g.blockOpen.empty() && s.contains(g.blockOpen)) ||
               (!g.triple.empty() && (s.contains(L"\"\"\"") || s.contains(L"'''"))) ||
               (g.heredoc && s.contains(L"<<")) || anyOpener(g.multi, s);
    case Flavor::markdown:
        return t.starts_with(L"```") || t.starts_with(L"~~~") || (!n.empty() && (n.front() == L'=' || n.front() == L'-'));
    case Flavor::markup: return s.contains(L'<');
    case Flavor::css: return s.contains(L"/*");
    case Flavor::org: return t.starts_with(L"#+") || (t.size() > 2 && t.front() == L':' && t.back() == L':');
    case Flavor::rst:
        return t.starts_with(L"..") || t.ends_with(L"::") || (n.size() >= 3 && !alpha(n[0]) && !digit(n[0]));
    case Flavor::adoc:
        return !t.empty() && (t.front() == L'[' || (t.size() >= 4 && View(L"-./+").contains(t[0]) && ruler(t, t[0], 4)));
    case Flavor::latex: return s.contains(L"\\begin");
    case Flavor::bibtex: return true;
    }
    return false;
}
bool Lexer::carries(View s, View next) const {
    if (!started_ || mode_ != Mode::none || aux_ != 0 || inner_) return true;
    if (grammar_->flavor == Flavor::reg) return regContinues(s, false);
    const auto limit = lineLimit(*grammar_);
    return opens(s.size() > limit ? s.substr(0, limit) : s, next.size() > limit ? next.substr(0, limit) : next);
}
void Lexer::skim(View s, View next) {
    if (!carries(s, next)) return;
    thread_local std::vector<Span> scratch;
    scratch.clear();
    line(s, next, scratch);
}

void Lexer::line(View s, std::vector<Span>& out) { line(s, View{}, out); }

void Lexer::line(View s, View next, std::vector<Span>& out) {
    const Grammar& g = *grammar_;
    const auto limit = lineLimit(g);
    const View whole = s;
    if (s.size() > limit) s = s.substr(0, limit);
    if (next.size() > limit) next = next.substr(0, limit);
    switch (g.flavor) {
    case Flavor::plain: break;
    case Flavor::code: {
        if (g.assembly) { assembly(s, out); break; }
        size_t from = 0;
        if (mode_ == Mode::none && (g.assign || g.targets)) {
            const auto start = skip(s, 0);
            size_t j = start;
            while (j < s.size() && (ident(s[j]) || s[j] == L'.' || s[j] == L'-' || s[j] == L'/' || s[j] == L'%')) ++j;
            const View tail = s.substr(skip(s, j));
            if (g.assign && j > start && (tail.starts_with(L"=") || tail.starts_with(L":=") ||
                tail.starts_with(L"::=") || tail.starts_with(L"?=") || tail.starts_with(L"+="))) {
                emit(out, start, j, Kind::property);
                from = j;
            } else if (g.targets && j > start && tail.starts_with(L":") && !tail.starts_with(L":=")) {
                emit(out, start, j, Kind::function);
                from = j;
            }
        }
        code(s, from, out);
        break;
    }
    case Flavor::yaml: yaml(s, out); break;
    case Flavor::ini: ini(s, out); break;
    case Flavor::rdp: rdp(s, out); break;
    case Flavor::reg: {
        const bool more = regContinues(whole, aux_ != 0);
        reg(s, more, out);
        aux_ = more ? 1 : 0;
        break;
    }
    case Flavor::prose: prose(s, next, out); break;
    case Flavor::markdown: markdown(s, next, out); break;
    case Flavor::markup: markup(s, out); break;
    case Flavor::css: css(s, out); break;
    case Flavor::batch: batch(s, out); break;
    case Flavor::org: org(s, out); break;
    case Flavor::rst: rst(s, next, out); break;
    case Flavor::adoc: adoc(s, out); break;
    case Flavor::latex: latex(s, out); break;
    case Flavor::bibtex: bibtex(s, out); break;
    case Flavor::subtitle: subtitleLine(s, out); break;
    case Flavor::diff: {
        if (s.empty()) break;
        Kind kind = Kind::plain;
        if (s.starts_with(L"+++") || s.starts_with(L"---") || s.starts_with(L"diff ") || s.starts_with(L"index ") ||
            s.starts_with(L"rename ") || s.starts_with(L"new file") || s.starts_with(L"deleted file") ||
            s.starts_with(L"similarity ") || s.starts_with(L"old mode") || s.starts_with(L"new mode"))
            kind = Kind::heading;
        else if (s.starts_with(L"@@")) kind = Kind::function;
        else if (s.front() == L'\\' || s.starts_with(L"Binary files") || s.starts_with(L"GIT binary patch")) kind = Kind::comment;
        else if (s.front() == L'+') kind = Kind::added;
        else if (s.front() == L'-') kind = Kind::removed;
        emit(out, 0, s.size(), kind);
        break;
    }
    }
    started_ = true;
}
}
