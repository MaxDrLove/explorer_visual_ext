#include "syntax.h"
#include <algorithm>
#include <string>

#undef pascal // windef.h defines it as a calling convention

namespace eve::syntax {
enum class Flavor : uint8_t {
    plain, code, yaml, ini, markdown, markup, css, diff, subtitle, batch, org, rst, adoc, latex, bibtex, rdp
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
         spaced = false, percent = false, hash = false;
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
            add(L" .h .hh .hpp .hxx .inl .ipp .cc .cpp .cxx .ino ", g);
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
            add(L" .cs ", g);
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
            add(L" .groovy ", g);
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
            add(L" .js .jsx .mjs .cjs .ts .tsx .mts .cts ", g);
        }
        {
            auto g = cLike(L"", L"", L"true false null");
            g.quotes = L"\"'";
            g.colonKeys = true;
            add(L" .json .jsonl .ndjson .jsonc .json5 .geojson .topojson .webmanifest .har .jsonld .ipynb ", g);
        }
        {
            auto g = hashLike(L"and as assert async await break class continue def del elif else except finally for "
                L"from global if import in is lambda nonlocal not or pass raise return try while with yield match "
                L"case", L"int float str bool list dict set tuple bytes object type complex frozenset self cls",
                L"True False None");
            g.triple = L"\"'";
            g.at = g.pascal = true;
            add(L" .py .pyw .pyi ", g);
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
            add(L" .rb .rbw .ru .rake .gemspec .podspec .rbi .jbuilder .thor ", g);
            g = cLike(L"abstract and array as break callable case catch class clone const continue declare default "
                L"do echo else elseif empty extends final finally fn for foreach function global goto if implements "
                L"include include_once instanceof insteadof interface isset list match namespace new or print "
                L"private protected public readonly require require_once return static switch throw trait try unset "
                L"use var while xor yield", L"int float string bool array object mixed void iterable self parent",
                L"true false null TRUE FALSE NULL");
            g.comment2 = L"#";
            g.dollar = g.pascal = true;
            g.heredoc = 2;
            add(L" .php ", g);
            g = hashLike(L"my our local sub if elsif else unless while until for foreach do return last next redo "
                L"use no package require print say and or not eq ne lt gt le ge cmp qw", L"", L"");
            g.dollar = true;
            g.heredoc = 1;
            add(L" .pl .pm ", g);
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
            add(L" .nim ", g);
        }
        {
            auto g = Grammar{};
            g.keywords = L"and break do else elseif end for function goto if in local not or repeat return then until while";
            g.literals = L"true false nil";
            g.comment1 = L"--";
            g.blockOpen = L"--[[";
            g.blockClose = L"]]";
            g.multi = L"[[|]]";
            add(L" .lua ", g);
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
            add(L" .hs ", g);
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
            add(L" .clj .cljs .cljc .edn .lisp .el .scm .rkt ", g);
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
            add(L" .ml .mli ", g);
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
            add(L" .vb .vbs ", g);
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
            add(L" .proto ", g);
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
            add(L" .glsl .hlsl .wgsl .frag .vert .comp .fx ", g);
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
            add(L" .sql ", g);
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
            add(L" .sh .bash .zsh .ksh .envrc ", g);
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
            add(L" .psd1 ", g);
            g = flavored(Flavor::batch);
            g.keywords = L"echo set if else not exist defined goto call for in do exit setlocal endlocal shift pause "
                L"start cd chdir md mkdir rd rmdir del copy xcopy move ren rename type cls title color pushd popd "
                L"errorlevel equ neq lss leq gtr geq";
            g.types = L"on off";
            g.quotes = L"\"";
            g.fold = g.percent = true;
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
            add(L" .gitignore .dockerignore .gitattributes ", g);
        }
        {
            auto g = flavored(Flavor::yaml);
            g.literals = L"true false null yes no on off True False Null ~";
            g.comment1 = L"#";
            g.spaced = true;
            add(L" .yaml .yml ", g);
            g = flavored(Flavor::ini);
            g.literals = L"true false";
            g.comment1 = L"#";
            add(L" .toml ", g);
            g = flavored(Flavor::ini);
            g.literals = L"true false yes no on off";
            g.comment1 = L"#";
            g.comment2 = L";";
            g.spaced = true;
            add(L" .cfg .conf .editorconfig .gitmodules .npmrc .reg .desktop ", g);
            g.comment2 = L"!";
            add(L" .properties ", g);
            g = flavored(Flavor::ini);
            g.comment1 = L"#";
            g.dollar = g.spaced = true;
            g.quotes = L"\"'";
            add(L" .env ", g);
            g = flavored(Flavor::markdown);
            add(L" .md .markdown ", g);
            g.mdx = true;
            add(L" .mdx ", g);
            add(L" .adoc .asciidoc ", flavored(Flavor::adoc));
            add(L" .rst ", flavored(Flavor::rst));
            add(L" .org ", flavored(Flavor::org));
            g = flavored(Flavor::markup);
            add(L" .xaml .csproj .vbproj .fsproj .vcxproj .props .targets .resx .xsd .xsl .xslt .plist .rss .atom "
                L".kml .gpx .erb ", g);
            g.sfc = true;
            add(L" .vue .svelte .astro ", g);
            g = flavored(Flavor::css);
            g.keywords = L"important";
            g.blockOpen = L"/*";
            g.blockClose = L"*/";
            g.dollar = g.hyphen = g.hash = true;
            add(L" .css ", g);
            g.comment1 = L"//";
            g.at = true;
            add(L" .scss .sass .less ", g);
            g = flavored(Flavor::diff);
            add(L" .diff .patch ", g);
            g = flavored(Flavor::subtitle);
            add(L" .srt .vtt .ass .ssa .sub .lrc ", g);
            add(L" .tex .latex .sty .cls .ltx ", flavored(Flavor::latex));
            add(L" .bib ", flavored(Flavor::bibtex));
            g = flavored(Flavor::ini);
            add(L" .ics ", g);
            add(L" .rdp ", flavored(Flavor::rdp));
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
        {".bibtex", ".bib"}, {".docker", ".dockerfile"}, {".objective-c", ".c"}};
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
        if (g.percent && (c == L'%' || c == L'!')) {
            size_t j = i + 1;
            const auto close = s.find(c, i + 1);
            if (c == L'%' && j < s.size() && (digit(s[j]) || s[j] == L'*' || s[j] == L'~')) {
                while (j < s.size() && (ident(s[j]) || s[j] == L'~' || s[j] == L'*')) ++j;
            } else if (close != npos && close > i + 1 && close - i < 64 &&
                       s.substr(i + 1, close - i - 1).find_first_of(L" \t") == npos) {
                j = close + 1;
            }
            if (j > i + 1) { emit(out, i, j, Kind::property); i = j; continue; }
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

void Lexer::ini(View s, std::vector<Span>& out) {
    const Grammar& g = *grammar_;
    const auto i = skip(s, 0);
    if (i >= s.size()) return;
    if (s[i] == L'[') { emit(out, i, s.size(), Kind::heading); return; }
    const View rest = s.substr(i);
    if ((!g.comment1.empty() && rest.starts_with(g.comment1)) || (!g.comment2.empty() && rest.starts_with(g.comment2))) {
        emit(out, i, s.size(), Kind::comment);
        return;
    }
    size_t from = i;
    if (const auto eq = s.find_first_of(L"=:", i); eq != npos) {
        auto end = eq;
        while (end > i && space(s[end - 1])) --end;
        if (end > i) { emit(out, i, end, Kind::property); from = eq + 1; }
    }
    code(s, from, out);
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

void Lexer::batch(View s, std::vector<Span>& out) {
    size_t i = skip(s, 0);
    if (i >= s.size()) return;
    if (s[i] == L'@') { emit(out, i, i + 1, Kind::keyword); i = skip(s, i + 1); }
    if (i >= s.size()) return;
    const View rest = s.substr(i);
    if (rest.starts_with(L"::") ||
        (rest.size() >= 3 && same(rest.substr(0, 3), L"rem", true) && (rest.size() == 3 || space(rest[3])))) {
        emit(out, i, s.size(), Kind::comment);
        return;
    }
    if (rest.front() == L':') { emit(out, i, s.size(), Kind::heading); return; }
    code(s, i, out);
}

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
    case Flavor::batch: case Flavor::rdp:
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
    return opens(s.size() > 512 ? s.substr(0, 512) : s, next.size() > 512 ? next.substr(0, 512) : next);
}
void Lexer::skim(View s, View next) {
    if (!carries(s, next)) return;
    thread_local std::vector<Span> scratch;
    scratch.clear();
    line(s, next, scratch);
}

void Lexer::line(View s, std::vector<Span>& out) { line(s, View{}, out); }

void Lexer::line(View s, View next, std::vector<Span>& out) {
    if (s.size() > 512) s = s.substr(0, 512);
    if (next.size() > 512) next = next.substr(0, 512);
    const Grammar& g = *grammar_;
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
