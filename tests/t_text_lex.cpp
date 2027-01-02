#include "harness.h"
using namespace eve;
using namespace tests;

// Token classes per language: compact, real-looking samples are lexed line by line and the colour class of chosen
// tokens is compared with the expected one. Every mismatch is collected so one run lists all of them.
namespace {
using syntax::Kind;
using Lines = std::vector<std::wstring_view>;

struct Expect {
    size_t line;
    std::wstring_view token;
    Kind kind;
};
struct Sample {
    std::string_view ext;
    Lines lines;
    std::vector<Expect> expect;
};

std::string_view name(Kind kind) {
    constexpr std::string_view names[]{"plain",    "keyword", "type",    "string", "number", "comment",
                                       "function", "property", "heading", "added",  "removed", "link",
                                       "muted"};
    return names[static_cast<size_t>(kind)];
}
std::string narrow(std::wstring_view s) {
    std::string out(s.size(), '?');
    for (size_t i = 0; i < s.size(); ++i) out[i] = s[i] < 128 ? static_cast<char>(s[i]) : '?';
    return out;
}
std::vector<std::vector<syntax::Span>> lex(std::string_view ext, const Lines& lines) {
    syntax::Lexer lexer(syntax::grammarFor(ext));
    std::vector<std::vector<syntax::Span>> spans(lines.size());
    for (size_t i = 0; i < lines.size(); ++i)
        lexer.line(lines[i], i + 1 < lines.size() ? lines[i + 1] : std::wstring_view{}, spans[i]);
    return spans;
}
Kind kindIn(const std::vector<syntax::Span>& spans, size_t at) {
    for (const auto& span : spans)
        if (span.start <= at && at < span.start + span.length) return span.kind;
    return Kind::plain;
}
std::string mismatches(const std::vector<Sample>& samples) {
    std::string report;
    for (const auto& sample : samples) {
        const auto spans = lex(sample.ext, sample.lines);
        for (const auto& e : sample.expect) {
            const auto at = sample.lines.at(e.line).find(e.token);
            if (at == std::wstring_view::npos) {
                report += std::format("{} line {}: token '{}' not in the sample\n", sample.ext, e.line, narrow(e.token));
                continue;
            }
            const auto got = kindIn(spans[e.line], at);
            if (got != e.kind)
                report += std::format("{} line {} '{}': expected {} got {}\n", sample.ext, e.line, narrow(e.token),
                                      name(e.kind), name(got));
        }
    }
    return report;
}
void run(const std::vector<Sample>& samples) {
    const auto report = mismatches(samples);
    if (!report.empty()) throw std::runtime_error("\n" + report);
}
Kind kind(std::string_view ext, const Lines& lines, size_t line, std::wstring_view token) {
    const auto spans = lex(ext, lines);
    const auto at = lines.at(line).find(token);
    CHECK(at != std::wstring_view::npos);
    return kindIn(spans[line], at);
}
}

EVE_TEST(text_lexer_assembly_and_gpu) {
    run({
        {".s",
         {L"    .globl main", L"main:", L"    mov x0, #42   // answer", L"    push %rbp     # save",
          L"    ldr r0, =msg  @ arm comment", L"msg: .asciz \"hello\"", L"/* block", L"   still */ nop",
          L"1:  b 1b", L"    movl $5, %eax"},
         {{0, L".globl", Kind::property}, {1, L"main", Kind::function}, {2, L"mov", Kind::keyword},
          {2, L"x0", Kind::type}, {2, L"#42", Kind::number}, {2, L"// answer", Kind::comment},
          {3, L"push", Kind::keyword}, {3, L"%rbp", Kind::type}, {3, L"# save", Kind::comment},
          {4, L"@ arm comment", Kind::comment}, {5, L"msg", Kind::function}, {5, L".asciz", Kind::property},
          {5, L"\"hello\"", Kind::string}, {6, L"/* block", Kind::comment}, {7, L"still", Kind::comment},
          {7, L"nop", Kind::keyword}, {8, L"1:", Kind::function}, {9, L"$5", Kind::number},
          {9, L"%eax", Kind::type}}},
        {".asm",
         {L"section .text", L"global _start", L"_start:", L"    mov eax, 0x1F ; exit code", L"msg db 'Hello', 0",
          L"%define SIZE 10"},
         {{0, L"section", Kind::keyword}, {1, L"global", Kind::keyword}, {2, L"_start", Kind::function},
          {3, L"mov", Kind::keyword}, {3, L"eax", Kind::type}, {3, L"0x1F", Kind::number},
          {3, L"; exit code", Kind::comment}, {4, L"msg", Kind::function}, {4, L"'Hello'", Kind::string},
          {5, L"%define", Kind::keyword}}},
        {".prisma",
         {L"datasource db {", L"  provider = \"postgresql\"", L"}", L"model User {",
          L"  id    Int     @id @default(autoincrement())", L"  email String  @unique // mail",
          L"  @@map(\"users\")", L"}", L"enum Role { USER ADMIN }"},
         {{0, L"datasource", Kind::keyword}, {1, L"\"postgresql\"", Kind::string}, {3, L"model", Kind::keyword},
          {3, L"User", Kind::type}, {4, L"Int", Kind::type}, {4, L"@id", Kind::function},
          {4, L"@default", Kind::function}, {5, L"// mail", Kind::comment}, {6, L"@@map", Kind::function},
          {8, L"enum", Kind::keyword}}},
        {".metal",
         {L"#include <metal_stdlib>", L"using namespace metal;",
          L"kernel void add(device const float* a [[buffer(0)]], uint id [[thread_position_in_grid]]) {",
          L"    threadgroup float tile[64]; // shared", L"}"},
         {{0, L"#include", Kind::keyword}, {1, L"using", Kind::keyword}, {2, L"kernel", Kind::keyword},
          {2, L"device", Kind::keyword}, {2, L"float", Kind::type}, {2, L"[[buffer(0)]]", Kind::function},
          {3, L"threadgroup", Kind::keyword}, {3, L"// shared", Kind::comment}}},
        {".cu",
         {L"__global__ void saxpy(int n, float a, float *x) {", L"    __shared__ float tile[32];",
          L"    saxpy<<<blocks, 256>>>(n, 2.0f, x);", L"    /* launch", L"       more */"},
         {{0, L"__global__", Kind::keyword}, {0, L"float", Kind::type}, {1, L"__shared__", Kind::keyword},
          {2, L"<<<", Kind::keyword}, {2, L">>>", Kind::keyword}, {2, L"256", Kind::number},
          {2, L"2.0f", Kind::number}, {4, L"more", Kind::comment}}},
        {".cuh", {L"__device__ __forceinline__ int twice(int v) { return v * 2; }"},
         {{0, L"__device__", Kind::keyword}, {0, L"__forceinline__", Kind::keyword}, {0, L"return", Kind::keyword}}},
        {".glsl",
         {L"#version 450", L"uniform mat4 mvp;", L"in vec3 position; // attribute",
          L"void main() { gl_Position = mvp * vec4(position, 1.0); }"},
         {{0, L"#version", Kind::keyword}, {1, L"uniform", Kind::keyword}, {1, L"mat4", Kind::type},
          {2, L"vec3", Kind::type}, {2, L"// attribute", Kind::comment}, {3, L"void", Kind::type},
          {3, L"1.0", Kind::number}}},
        {".hlsl",
         {L"cbuffer Frame : register(b0) { float4x4 world; };", L"float4 main(float2 uv : TEXCOORD0) : SV_Target {",
          L"    return float4(uv, 0, 1); // uv"},
         {{0, L"cbuffer", Kind::keyword}, {0, L"float4x4", Kind::type}, {1, L"float2", Kind::type},
          {2, L"return", Kind::keyword}, {2, L"// uv", Kind::comment}}},
        {".wgsl",
         {L"@group(0) @binding(0) var<uniform> time: f32;", L"@vertex fn vs(@location(0) p: vec2<f32>) -> @builtin(position) vec4<f32> {",
          L"    let x = 1.5; // pos"},
         {{0, L"var", Kind::keyword}, {0, L"f32", Kind::type}, {1, L"fn", Kind::keyword}, {1, L"vec2", Kind::type},
          {2, L"let", Kind::keyword}, {2, L"1.5", Kind::number}, {2, L"// pos", Kind::comment}}},
        {".frag", {L"#version 330 core", L"out vec4 color;", L"void main() { color = vec4(1.0); }"},
         {{0, L"#version", Kind::keyword}, {1, L"vec4", Kind::type}, {2, L"1.0", Kind::number}}},
    });
}

EVE_TEST(text_lexer_web_languages) {
    run({
        {".jsx",
         {L"import React from 'react';", L"const App = () => <div className=\"x\">{count}</div>; // view"},
         {{0, L"import", Kind::keyword}, {0, L"'react'", Kind::string}, {1, L"const", Kind::keyword},
          {1, L"// view", Kind::comment}}},
        {".mjs", {L"export default async function load() { await fetch(`/x`); } // go"},
         {{0, L"export", Kind::keyword}, {0, L"async", Kind::keyword}, {0, L"`/x`", Kind::string}, {0, L"// go", Kind::comment}}},
        {".cjs", {L"const fs = require('fs'); /* node */ module.exports = 42;"},
         {{0, L"const", Kind::keyword}, {0, L"'fs'", Kind::string}, {0, L"/* node */", Kind::comment},
          {0, L"42", Kind::number}}},
        {".mts", {L"export type Id = string; interface Box<T> { value: T }"},
         {{0, L"export", Kind::keyword}, {0, L"interface", Kind::keyword}, {0, L"string", Kind::type}}},
        {".cts", {L"import type { A } from \"./a.cjs\"; // typed"},
         {{0, L"import", Kind::keyword}, {0, L"\"./a.cjs\"", Kind::string}, {0, L"// typed", Kind::comment}}},
        {".scss",
         {L"$primary: #3b82f6; // brand", L".card { &:hover { color: darken($primary, 10%); } }", L"@mixin round { border-radius: 4px; }"},
         {{0, L"// brand", Kind::comment}, {0, L"#3b82f6", Kind::number}, {1, L"color", Kind::property},
          {2, L"@mixin", Kind::keyword}, {2, L"border-radius", Kind::property}}},
        {".less", {L"@color: #333; // c", L".box { color: @color; .rounded(4px); }"},
         {{0, L"// c", Kind::comment}, {1, L"color", Kind::property}}},
        {".sass", {L"$font: Helvetica, sans-serif", L"body", L"  font: 100% $font // base"},
         {{0, L"$font", Kind::property}, {2, L"// base", Kind::comment}}},
        {".css",
         {L"@media (min-width: 600px) {", L"  a:hover { color: #fff; margin: 0 auto; } /* link */", L"}"},
         {{0, L"@media", Kind::keyword}, {1, L"color", Kind::property}, {1, L"#fff", Kind::number},
          {1, L"/* link */", Kind::comment}}},
        {".graphql",
         {L"type Query { user(id: ID!): User } # root", L"query Q($id: ID!) { user(id: $id) { name } }",
          L"\"\"\"doc", L"more\"\"\""},
         {{0, L"type", Kind::keyword}, {0, L"# root", Kind::comment}, {0, L"ID", Kind::type}, {1, L"query", Kind::keyword},
          {3, L"more", Kind::string}}},
        {".gql", {L"fragment F on User { id name }", L"mutation { like(id: 1) }"},
         {{0, L"fragment", Kind::keyword}, {1, L"mutation", Kind::keyword}, {1, L"1", Kind::number}}},
    });
}

EVE_TEST(text_lexer_single_file_components) {
    run({
        {".vue",
         {L"<template>", L"  <div class=\"a\">{{ msg }}</div>", L"</template>", L"<script setup lang=\"ts\">",
          L"import { ref } from 'vue'", L"const n: number = 1 // counter", L"</script>", L"<style scoped>",
          L".a { color: red; /* c */ }", L"</style>"},
         {{0, L"template", Kind::keyword}, {1, L"class", Kind::property}, {1, L"\"a\"", Kind::string},
          {4, L"import", Kind::keyword}, {4, L"'vue'", Kind::string}, {5, L"number", Kind::type},
          {5, L"// counter", Kind::comment}, {7, L"style", Kind::keyword}, {8, L"color", Kind::property},
          {8, L"/* c */", Kind::comment}}},
        {".svelte",
         {L"<script>", L"  let count = 0; // state", L"</script>", L"<button on:click={() => count++}>{count}</button>",
          L"<style>", L"  button { color: blue; }", L"</style>"},
         {{1, L"let", Kind::keyword}, {1, L"0", Kind::number}, {1, L"// state", Kind::comment},
          {5, L"color", Kind::property}}},
        {".astro",
         {L"---", L"import Layout from '../layouts/Layout.astro';", L"const title = \"Hi\"; // front matter", L"---",
          L"<Layout title={title}><h1>Hello</h1></Layout>", L"<style>", L"  h1 { color: teal; }", L"</style>"},
         {{1, L"import", Kind::keyword}, {1, L"'../layouts/Layout.astro'", Kind::string}, {2, L"const", Kind::keyword},
          {2, L"// front matter", Kind::comment}, {6, L"color", Kind::property}}},
        {".mdx",
         {L"import { Chart } from './chart.jsx'", L"", L"# Title", L"", L"<Chart year={2024} />", L"", L"```js",
          L"const a = 1 // js", L"```"},
         {{0, L"import", Kind::keyword}, {0, L"'./chart.jsx'", Kind::string}, {2, L"Title", Kind::heading},
          {7, L"const", Kind::keyword}, {7, L"// js", Kind::comment}}},
    });
}

EVE_TEST(text_lexer_jvm_and_mobile_languages) {
    run({
        {".kt", {L"data class User(val name: String?) { fun greet() = \"hi $name\" } // kotlin"},
         {{0, L"data", Kind::keyword}, {0, L"val", Kind::keyword}, {0, L"fun", Kind::keyword},
          {0, L"String", Kind::type}, {0, L"// kotlin", Kind::comment}}},
        {".kts", {L"plugins { kotlin(\"jvm\") version \"1.9.0\" }", L"val x = 3 /* c */"},
         {{0, L"\"jvm\"", Kind::string}, {1, L"val", Kind::keyword}, {1, L"/* c */", Kind::comment}}},
        {".swift", {L"struct Point { let x: Int; var y = 2.5 } // swift", L"@MainActor func run() async throws {}"},
         {{0, L"struct", Kind::keyword}, {0, L"let", Kind::keyword}, {0, L"Int", Kind::type},
          {0, L"2.5", Kind::number}, {0, L"// swift", Kind::comment}, {1, L"@MainActor", Kind::function},
          {1, L"func", Kind::keyword}, {1, L"async", Kind::keyword}}},
        {".dart", {L"class A extends B { final int x = 1; } // dart", L"Future<void> main() async => print('hi');"},
         {{0, L"class", Kind::keyword}, {0, L"extends", Kind::keyword}, {0, L"final", Kind::keyword},
          {0, L"// dart", Kind::comment}, {1, L"async", Kind::keyword}, {1, L"'hi'", Kind::string}}},
        {".scala", {L"case class P(a: Int) extends Base { def f = 1 } // s", L"val s = \"\"\"multi", L"line\"\"\""},
         {{0, L"case", Kind::keyword}, {0, L"def", Kind::keyword}, {0, L"Int", Kind::type}, {0, L"// s", Kind::comment},
          {2, L"line", Kind::string}}},
        {".gradle",
         {L"plugins { id 'java' }", L"dependencies { implementation \"org.x:y:1.0\" } // deps", L"task hello { doLast { println 'hi' } }"},
         {{0, L"'java'", Kind::string}, {1, L"\"org.x:y:1.0\"", Kind::string}, {1, L"// deps", Kind::comment},
          {2, L"task", Kind::keyword}}},
    });
}

EVE_TEST(text_lexer_scripting_languages) {
    run({
        {".rb", {L"class Greeter < Base # ruby", L"  def hello(name) = puts(\"hi #{name}\")", L"  attr :sym, :other", L"end"},
         {{0, L"class", Kind::keyword}, {0, L"# ruby", Kind::comment}, {1, L"def", Kind::keyword},
          {1, L"\"hi #{name}\"", Kind::string}, {2, L":sym", Kind::property}, {3, L"end", Kind::keyword}}},
        {".php", {L"<?php namespace App; use Foo\\Bar; // php", L"function f(int $a): ?string { return $a . \"x\"; }"},
         {{0, L"namespace", Kind::keyword}, {0, L"// php", Kind::comment}, {1, L"function", Kind::keyword},
          {1, L"int", Kind::type}, {1, L"$a", Kind::property}, {1, L"\"x\"", Kind::string}}},
        {".lua", {L"local function add(a, b) return a + b end -- sum", L"--[[ block", L"still ]] print(nil)"},
         {{0, L"local", Kind::keyword}, {0, L"function", Kind::keyword}, {0, L"-- sum", Kind::comment},
          {1, L"--[[ block", Kind::comment}, {2, L"still", Kind::comment}, {2, L"nil", Kind::keyword}}},
        {".r", {L"library(ggplot2) # load", L"f <- function(x, ...) { if (x > 1L) TRUE else NULL }"},
         {{0, L"# load", Kind::comment}, {1, L"function", Kind::keyword}, {1, L"if", Kind::keyword},
          {1, L"1L", Kind::number}, {1, L"TRUE", Kind::keyword}}},
        {".jl", {L"function area(r::Float64) # julia", L"    return π * r ^ 2", L"end", L"#= block", L"still =# x = 1"},
         {{0, L"function", Kind::keyword}, {0, L"# julia", Kind::comment}, {1, L"return", Kind::keyword},
          {4, L"still", Kind::comment}, {4, L"x", Kind::plain}}},
        {".ex", {L"defmodule Greeter do # elixir", L"  def hello(name), do: \"hi #{name}\"", L"  @spec hello(String.t()) :: atom", L"end"},
         {{0, L"defmodule", Kind::keyword}, {0, L"# elixir", Kind::comment}, {1, L"def", Kind::keyword},
          {1, L"\"hi #{name}\"", Kind::string}, {3, L"end", Kind::keyword}}},
        {".exs", {L"ExUnit.start() # test", L"test \"adds\" do assert 1 + 1 == 2 end"},
         {{0, L"# test", Kind::comment}, {1, L"\"adds\"", Kind::string}, {1, L"do", Kind::keyword}}},
        {".proto",
         {L"syntax = \"proto3\";", L"message Person { string name = 1; repeated int32 ids = 2; } // pb",
          L"service S { rpc Get(Req) returns (Res); }"},
         {{0, L"syntax", Kind::keyword}, {0, L"\"proto3\"", Kind::string}, {1, L"message", Kind::keyword},
          {1, L"string", Kind::type}, {1, L"repeated", Kind::keyword}, {1, L"int32", Kind::type},
          {1, L"// pb", Kind::comment}, {2, L"service", Kind::keyword}, {2, L"rpc", Kind::keyword}}},
    });
}

EVE_TEST(text_lexer_functional_and_systems_languages) {
    run({
        {".nim", {L"proc greet(name: string): int = # nim", L"  echo \"hi \", name", L"  result = 0x1F", L"#[ block", L"still ]# let x = 1"},
         {{0, L"proc", Kind::keyword}, {0, L"string", Kind::type}, {0, L"# nim", Kind::comment},
          {1, L"echo", Kind::keyword}, {1, L"\"hi \"", Kind::string}, {2, L"0x1F", Kind::number},
          {4, L"still", Kind::comment}, {4, L"let", Kind::keyword}}},
        {".zig",
         {L"const std = @import(\"std\");", L"pub fn main() !void { var i: u32 = 0; _ = i; } // zig",
          L"const s = \\\\multiline"},
         {{0, L"const", Kind::keyword}, {0, L"@import", Kind::function}, {0, L"\"std\"", Kind::string},
          {1, L"pub", Kind::keyword}, {1, L"fn", Kind::keyword}, {1, L"u32", Kind::type}, {1, L"// zig", Kind::comment},
          {2, L"\\\\multiline", Kind::string}}},
        {".erl",
         {L"-module(hello).", L"-export([greet/1]).", L"greet(Name) -> io:format(\"hi ~s~n\", [Name]). % say",
          L"%% doc"},
         {{0, L"-module", Kind::keyword}, {1, L"-export", Kind::keyword}, {2, L"\"hi ~s~n\"", Kind::string},
          {2, L"% say", Kind::comment}, {3, L"%% doc", Kind::comment}}},
        {".hs",
         {L"module Main where", L"import Data.List (sort) -- imports", L"{- block", L"   still -} main :: IO ()",
          L"main = putStrLn \"hi\" >> print (1 + 2)", L"data Shape = Circle Double | Square Double"},
         {{0, L"module", Kind::keyword}, {0, L"where", Kind::keyword}, {1, L"import", Kind::keyword},
          {1, L"-- imports", Kind::comment}, {2, L"{- block", Kind::comment}, {3, L"still", Kind::comment},
          {3, L"IO", Kind::type}, {4, L"\"hi\"", Kind::string}, {4, L"1", Kind::number},
          {5, L"data", Kind::keyword}, {5, L"Circle", Kind::type}}},
        {".ml",
         {L"let rec fact n = if n <= 1 then 1 else n * fact (n - 1) (* ocaml *)", L"type t = A of int | B",
          L"(* block", L"   still *) open Printf"},
         {{0, L"let", Kind::keyword}, {0, L"rec", Kind::keyword}, {0, L"if", Kind::keyword},
          {0, L"(* ocaml *)", Kind::comment}, {1, L"type", Kind::keyword}, {1, L"of", Kind::keyword},
          {2, L"(* block", Kind::comment}, {3, L"still", Kind::comment}, {3, L"open", Kind::keyword}}},
        {".clj",
         {L"(ns demo.core (:require [clojure.string :as str]))", L"(defn greet [name] (str \"hi \" name)) ; clj",
          L"(def ^:private n 42)"},
         {{0, L"ns", Kind::keyword}, {0, L":require", Kind::property}, {1, L"defn", Kind::keyword},
          {1, L"\"hi \"", Kind::string}, {1, L"; clj", Kind::comment}, {2, L"def", Kind::keyword},
          {2, L"42", Kind::number}}},
        {".fs",
         {L"let add x y = x + y // f#", L"type Person = { Name: string; Age: int }", L"(* block", L"   still *) let z = 1"},
         {{0, L"let", Kind::keyword}, {0, L"// f#", Kind::comment}, {1, L"type", Kind::keyword},
          {1, L"string", Kind::type}, {2, L"(* block", Kind::comment}, {3, L"still", Kind::comment}}},
        {".fsx", {L"#r \"nuget: FSharp.Data\"", L"let xs = [ 1; 2; 3 ] |> List.map (fun x -> x * 2)"},
         {{1, L"let", Kind::keyword}, {1, L"fun", Kind::keyword}, {1, L"1", Kind::number}}},
        {".vb",
         {L"Public Class Form1 ' visual basic", L"    Private Sub Go(ByVal n As Integer)", L"        Dim s As String = \"x\"",
          L"    End Sub"},
         {{0, L"Public", Kind::keyword}, {0, L"Class", Kind::keyword}, {0, L"' visual basic", Kind::comment},
          {1, L"Sub", Kind::keyword}, {1, L"Integer", Kind::type}, {2, L"Dim", Kind::keyword},
          {2, L"\"x\"", Kind::string}, {3, L"End", Kind::keyword}}},
    });
}

EVE_TEST(text_lexer_lisp_and_erlang_documentation_strings) {
    run({
        // A docstring keeps its string colour over several lines, escaped quotes included; code resumes after it.
        {".clj",
         {L"(defn greet", L"  \"Says hello, then returns true: 42", L"  and a \\\" quote with nil inside\"",
          L"  [name] (println \"hi\") ; done"},
         {{0, L"defn", Kind::keyword}, {1, L"Says", Kind::string}, {1, L"true", Kind::string},
          {1, L"42", Kind::string}, {2, L"and", Kind::string}, {2, L"nil", Kind::string},
          {3, L"name", Kind::plain}, {3, L"\"hi\"", Kind::string}, {3, L"; done", Kind::comment}}},
        // Character literals are not strings: `\"` opens nothing and `\;` starts no comment.
        {".clj",
         {L"(def quote-char \\\")", L"(def n 7)", L"(def semi \\; 1) (def nl \\newline) ; ok"},
         {{0, L"\\\"", Kind::string}, {1, L"def", Kind::keyword}, {1, L"7", Kind::number},
          {2, L"\\;", Kind::string}, {2, L"1", Kind::number}, {2, L"\\newline", Kind::string},
          {2, L"; ok", Kind::comment}}},
        // Common Lisp, Scheme and Racket block comments nest.
        {".lisp",
         {L"#| block comment", L"   (defun ignored () nil) |#", L"#| a #| b |# c |# (defun live () t)"},
         {{0, L"#| block", Kind::comment}, {1, L"defun", Kind::comment}, {2, L"c", Kind::comment},
          {2, L"defun", Kind::keyword}}},
        // OTP 27 triple-quoted documentation: the body is a string, quotes inside it do not end it.
        {".erl",
         {L"-module(hello).", L"-moduledoc \"\"\"", L"Greets the \"world\" with `hello`: 1 + 2.", L"\"\"\".",
          L"-doc \"One line.\".", L"greet() -> ok."},
         {{1, L"-moduledoc", Kind::keyword}, {2, L"Greets", Kind::string}, {2, L"world", Kind::string},
          {2, L"1 + 2", Kind::string}, {3, L"\"\"\"", Kind::string}, {4, L"-doc", Kind::keyword},
          {4, L"\"One line.\"", Kind::string}, {5, L"greet", Kind::function}}},
    });
}

EVE_TEST(text_lexer_config_and_devops_languages) {
    run({
        {".tf",
         {L"resource \"aws_instance\" \"web\" {", L"  ami = \"ami-123\" # image", L"  count = var.n + 1", L"}",
          L"variable \"n\" { default = true }"},
         {{0, L"resource", Kind::keyword}, {0, L"\"aws_instance\"", Kind::string}, {1, L"ami", Kind::property},
          {1, L"# image", Kind::comment}, {2, L"1", Kind::number}, {4, L"variable", Kind::keyword},
          {4, L"true", Kind::keyword}}},
        {".hcl", {L"server { port = 8080 } // hcl", L"/* block", L"still */"},
         {{0, L"8080", Kind::number}, {0, L"// hcl", Kind::comment}, {2, L"still", Kind::comment}}},
        {".tfvars", {L"region = \"eu-west-1\"", L"tags = { env = \"dev\" }"},
         {{0, L"region", Kind::property}, {0, L"\"eu-west-1\"", Kind::string}}},
        {".nix",
         {L"{ pkgs ? import <nixpkgs> {} }: # nix", L"pkgs.mkShell { buildInputs = [ pkgs.git ]; }", L"let x = 1; in x + 2",
          L"''", L"  multi ''${x}", L"''"},
         {{0, L"# nix", Kind::comment}, {2, L"let", Kind::keyword}, {2, L"in", Kind::keyword}, {2, L"1", Kind::number},
          {4, L"multi", Kind::string}}},
        {".mk",
         {L"CC := gcc # compiler", L"all: main.o util.o", L"\t$(CC) -o $@ $^", L"ifeq ($(OS),Windows_NT)", L"endif",
          L".PHONY: all"},
         {{0, L"CC", Kind::property}, {0, L"# compiler", Kind::comment}, {1, L"all", Kind::function},
          {2, L"$(CC)", Kind::property}, {2, L"$@", Kind::property}, {3, L"ifeq", Kind::keyword}}},
        {".psm1",
         {L"function Get-Thing { param([string]$Name) # ps", L"    Write-Host \"hi $Name\" -ForegroundColor Green", L"    if ($Name -eq 'x') { return 1 }",
          L"}", L"<# block", L"still #> Export-ModuleMember -Function Get-Thing"},
         {{0, L"function", Kind::keyword}, {0, L"# ps", Kind::comment}, {1, L"Write-Host", Kind::function},
          {1, L"-ForegroundColor", Kind::property}, {2, L"if", Kind::keyword}, {2, L"-eq", Kind::keyword},
          {2, L"'x'", Kind::string}, {2, L"return", Kind::keyword}, {4, L"<# block", Kind::comment},
          {5, L"still", Kind::comment}, {5, L"Export-ModuleMember", Kind::function}}},
        {".psd1", {L"@{", L"    ModuleVersion = '1.0.0' # version", L"    Author = \"me\"", L"}"},
         {{1, L"ModuleVersion", Kind::property}, {1, L"'1.0.0'", Kind::string}, {1, L"# version", Kind::comment},
          {2, L"Author", Kind::property}}},
        {".ps1", {L"$items = Get-ChildItem -Path . -Recurse # list", L"@\"", L"here $x", L"\"@", L"Write-Output 1"},
         {{0, L"$items", Kind::property}, {0, L"Get-ChildItem", Kind::function}, {0, L"-Path", Kind::property},
          {0, L"# list", Kind::comment}, {2, L"here", Kind::string}, {4, L"Write-Output", Kind::function}}},
        {".fish",
         {L"function greet --description 'say hi'", L"    set -l name $argv[1] # first", L"    if test -n \"$name\"; echo hi $name; end",
          L"end", L"abbr -a gco 'git checkout'"},
         {{0, L"function", Kind::keyword}, {0, L"'say hi'", Kind::string}, {1, L"set", Kind::keyword},
          {1, L"$argv", Kind::property}, {1, L"# first", Kind::comment}, {2, L"if", Kind::keyword},
          {2, L"\"$name\"", Kind::string}, {2, L"end", Kind::keyword}, {3, L"end", Kind::keyword}}},
        {".bash",
         {L"#!/usr/bin/env bash", L"set -euo pipefail", L"name=\"$1\" # arg", L"cat <<EOF", L"body $name", L"EOF",
          L"if [[ -f x ]]; then echo ok; fi"},
         {{0, L"#!/usr/bin/env bash", Kind::comment}, {2, L"# arg", Kind::comment}, {4, L"body", Kind::string},
          {5, L"EOF", Kind::keyword}, {6, L"if", Kind::keyword}, {6, L"then", Kind::keyword}, {6, L"fi", Kind::keyword}}},
        {".zsh", {L"autoload -Uz compinit && compinit # z", L"for f in *.txt; do echo $f; done"},
         {{0, L"# z", Kind::comment}, {1, L"for", Kind::keyword}, {1, L"do", Kind::keyword}, {1, L"done", Kind::keyword}}},
        {".cmd", {L"@echo off", L"rem comment", L"set NAME=World", L"echo Hello %NAME%", L"if exist x.txt goto :end", L":end"},
         {{0, L"echo", Kind::type}, {1, L"rem comment", Kind::comment}, {2, L"set", Kind::type},
          {3, L"%NAME%", Kind::function}, {4, L"if", Kind::keyword}, {4, L"goto", Kind::keyword}}},
        {".properties", {L"# comment", L"app.name=Demo", L"app.path = C:\\tmp", L"! bang"},
         {{0, L"# comment", Kind::comment}, {1, L"app.name", Kind::property}, {3, L"! bang", Kind::comment}}},
        {".conf", {L"# nginx", L"worker_processes 4;", L"[section]", L"key = value ; tail"},
         {{0, L"# nginx", Kind::comment}, {2, L"[section]", Kind::heading}}},
        {".cfg", {L"; config", L"[core]", L"name = x"},
         {{0, L"; config", Kind::comment}, {1, L"[core]", Kind::heading}, {2, L"name", Kind::property}}},
        {".ndjson", {L"{\"id\": 1, \"name\": \"a\", \"ok\": true}", L"{\"id\": 2, \"name\": null}"},
         {{0, L"\"id\"", Kind::property}, {0, L"1", Kind::number}, {0, L"\"a\"", Kind::string},
          {0, L"true", Kind::keyword}, {1, L"null", Kind::keyword}}},
    });
}

EVE_TEST(text_lexer_remote_desktop_files) {
    run({
        {".rdp",
         {L"screen mode id:i:2", L"full address:s:server.example.com", L"username:s:CORP\\alice",
          L"password 51:b:01000000D08C9DDF", L"alternate shell:s:", L"gatewayusagemethod:i:4", L"malformed line: value",
          L"; not a comment, just a setting:s:x"},
         {{0, L"screen mode id", Kind::property}, {0, L"i:2", Kind::type}, {0, L"2", Kind::number},
          {1, L"full address", Kind::property}, {1, L"s:server", Kind::type},
          {1, L"server.example.com", Kind::string}, {2, L"CORP", Kind::string},
          {3, L"password 51", Kind::property}, {3, L"01000000D08C9DDF", Kind::comment},
          {4, L"alternate shell", Kind::property}, {5, L"4", Kind::number},
          {6, L"malformed line", Kind::property}, {6, L"value", Kind::string}}},
    });
    // A single line never carries anything over to the next one.
    CHECK(kind(".rdp", {L"a:b:c", L"x:i:1"}, 1, L"1") == Kind::number);
}

EVE_TEST(text_lexer_registry_files) {
    run({
        {".reg",
         {L"Windows Registry Editor Version 5.00", L"", L"[HKEY_CURRENT_USER\\Software\\Acme\\Tool]", L"@=\"default\"",
          LR"("Path"="C:\\Program Files\\Tool \"x\"")", L"\"Enabled\"=dword:00000001",
          L"\"Big\"=qword:00000000000000ff", L"\"Blob\"=hex:de,ad,be,ef", L"\"Multi\"=hex(7):41,00,42,00,\\",
          L"  43,00,00,00,00,00", L"\"Gone\"=-", L"[-HKEY_CURRENT_USER\\Software\\Old]", L"; a comment",
          L"[HKEY_CLASSES_ROOT\\.txt]"},
         {{0, L"Windows Registry Editor", Kind::keyword}, {2, L"HKEY_CURRENT_USER", Kind::type},
          {2, L"\\", Kind::muted}, {2, L"Software", Kind::heading}, {2, L"Acme", Kind::heading},
          {2, L"Tool", Kind::function}, {3, L"@", Kind::property}, {3, L"\"default\"", Kind::string},
          {4, L"\"Path\"", Kind::property}, {4, L"C:", Kind::string}, {4, L"x", Kind::string},
          {5, L"\"Enabled\"", Kind::property}, {5, L"dword:", Kind::type}, {5, L"00000001", Kind::number},
          {6, L"qword:", Kind::type}, {6, L"00000000000000ff", Kind::number}, {7, L"hex:", Kind::type},
          {7, L"de,ad,be,ef", Kind::number}, {8, L"hex(7):", Kind::type}, {8, L"41,00,42,00,", Kind::number},
          {8, L"\\", Kind::muted}, {9, L"43,00,00,00,00,00", Kind::number}, {10, L"\"Gone\"", Kind::property},
          {10, L"-", Kind::removed}, {11, L"[-HKEY_CURRENT_USER\\Software\\Old]", Kind::removed},
          {12, L"; a comment", Kind::comment}, {13, L"HKEY_CLASSES_ROOT", Kind::type},
          {13, L".txt", Kind::function}}},
        {".reg", {L"REGEDIT4", L"[HKLM\\SOFTWARE\\Acme]", L"\"Version\"=\"1.0\""},
         {{0, L"REGEDIT4", Kind::keyword}, {1, L"HKLM", Kind::type}, {1, L"Acme", Kind::function},
          {2, L"\"1.0\"", Kind::string}}},
    });
}

// A hex value goes on while its lines end with a backslash; a lexer that only skims the earlier lines must agree.
EVE_TEST(text_lexer_registry_hex_continues_over_lines) {
    const Lines lines{L"\"Multi\"=hex:41,00,\\", L"  42,00,\\", L"  43,00", L"\"Next\"=dword:00000002", L"  9,9"};
    const auto whole = lex(".reg", lines);
    CHECK(kindIn(whole[1], 2) == Kind::number);
    CHECK(kindIn(whole[2], 2) == Kind::number);
    CHECK(kindIn(whole[3], 0) == Kind::property);
    CHECK(kindIn(whole[4], 2) == Kind::plain);

    syntax::Lexer lexer(syntax::grammarFor(".reg"));
    lexer.skim(lines[0]);
    CHECK(lexer.carries(lines[1]));
    lexer.skim(lines[1]);
    CHECK(lexer.carries(lines[2]));
    lexer.skim(lines[2]);
    CHECK(!lexer.carries(lines[3]));
    std::vector<syntax::Span> spans;
    lexer.line(lines[3], spans);
    CHECK(!spans.empty() && spans[0].kind == Kind::property);

    // Only a hex value can continue; a string that happens to end with a backslash cannot.
    syntax::Lexer other(syntax::grammarFor(".reg"));
    other.skim(L"\"Dir\"=\"C:\\\\\"");
    CHECK(!other.carries(L"  43,00"));
}

EVE_TEST(text_lexer_settings_files) {
    run({
        {".ini",
         {L"; php.ini", L"[PHP]", L"engine = On", L"memory_limit = 128M", L"display_errors=Off ; hide them",
          L"error_log = \"C:\\logs\\php.log\"", L"precision = 14", L"[remote \"origin\"]",
          L"url = https://example.org/acme/tool.git", L"color = #ff8800",
          L"clsid = {00000000-0000-0000-C000-000000000046}", L"root = %SystemRoot%\\system32", L"home = ${HOME}/bin",
          L"items[] = 3", L"version = 1.2.3", L"# hash comment", L"path = C:\\Tools\\bin # tools"},
         {{0, L"; php.ini", Kind::comment}, {1, L"[PHP]", Kind::heading}, {2, L"engine", Kind::property},
          {2, L"On", Kind::keyword}, {3, L"memory_limit", Kind::property}, {3, L"128M", Kind::number},
          {4, L"display_errors", Kind::property}, {4, L"Off", Kind::keyword}, {4, L"; hide them", Kind::comment},
          {5, L"\"C:\\logs\\php.log\"", Kind::string}, {6, L"14", Kind::number},
          {7, L"[remote \"origin\"]", Kind::heading}, {8, L"https://example.org/acme/tool.git", Kind::string},
          {9, L"#ff8800", Kind::number}, {10, L"{00000000-0000-0000-C000-000000000046}", Kind::number},
          {11, L"%SystemRoot%", Kind::function}, {11, L"\\system32", Kind::string}, {12, L"${HOME}", Kind::function},
          {13, L"items[]", Kind::property}, {13, L"3", Kind::number}, {14, L"1.2.3", Kind::number},
          {15, L"# hash comment", Kind::comment}, {16, L"C:\\Tools\\bin", Kind::string},
          {16, L"# tools", Kind::comment}}},
        {".inf", {L"[Version]", L"Signature=\"$Windows NT$\"", L"DriverVer=06/21/2006,10.0.19041.1", L"[Strings]",
                  L"Mfg = \"Acme\" ; maker"},
         {{0, L"[Version]", Kind::heading}, {1, L"Signature", Kind::property}, {1, L"Windows", Kind::string},
          {2, L"DriverVer", Kind::property}, {3, L"[Strings]", Kind::heading}, {4, L"Mfg", Kind::property},
          {4, L"\"Acme\"", Kind::string}, {4, L"; maker", Kind::comment}}},
        {".gitconfig", {L"[core]", L"\tautocrlf = true", L"[alias]", L"\tco = checkout"},
         {{0, L"[core]", Kind::heading}, {1, L"autocrlf", Kind::property}, {1, L"true", Kind::keyword},
          {3, L"co", Kind::property}}},
        {".desktop", {L"[Desktop Entry]", L"Name=Editor", L"Exec=editor --new %U", L"Terminal=false"},
         {{0, L"[Desktop Entry]", Kind::heading}, {1, L"Name", Kind::property}, {2, L"%U", Kind::function},
          {3, L"false", Kind::keyword}}},
        {".toml", {L"[package]", L"name = \"eve\"", L"edition = 2021", L"[[bin]]", L"default = true",
                   L"tags = [\"a\", \"b\"]  # list"},
         {{0, L"[package]", Kind::heading}, {1, L"name", Kind::property}, {1, L"\"eve\"", Kind::string},
          {2, L"2021", Kind::number}, {3, L"[[bin]]", Kind::heading}, {4, L"true", Kind::keyword},
          {5, L"tags", Kind::property}, {5, L"\"b\"", Kind::string}, {5, L"# list", Kind::comment}}},
        {".editorconfig", {L"root = true", L"[*.{js,py}]", L"indent_size = 4"},
         {{1, L"[*.{js,py}]", Kind::heading}, {2, L"indent_size", Kind::property}, {2, L"4", Kind::number}}},
        {".properties", {L"app.path = C:\\tmp", L"greeting = Hello, \\", L"    World"},
         {{0, L"C:\\tmp", Kind::string}, {1, L"\\", Kind::muted}}},
        {".env", {L"# secrets", L"export API_KEY=\"abc-123\"", L"URL=https://example.org/x"},
         {{0, L"# secrets", Kind::comment}, {1, L"\"abc-123\"", Kind::string},
          {2, L"https://example.org/x", Kind::string}}},
    });
    // A colon inside a value or a host address never makes a key.
    CHECK(kind(".ini", {L"127.0.0.1:8080"}, 0, L"127.0.0.1:8080") != Kind::property);
    CHECK(kind(".cfg", {L"path: C:\\dir"}, 0, L"path") == Kind::property);
}

EVE_TEST(text_lexer_batch_files) {
    run({
        {".bat",
         {L"@echo off", L"setlocal enabledelayedexpansion", L"rem ---- build script ----", L":: another comment",
          L"set \"OUT=%~dp0build\"", L"set /a COUNT=COUNT+1", L"if not exist \"%OUT%\" mkdir \"%OUT%\"",
          L"for %%i in (*.txt) do echo %%i", L"call :log \"starting %1\"", L"copy a.txt b.txt >nul 2>&1",
          L"if errorlevel 1 goto :fail", L"echo !COUNT! done", L"goto :eof", L":log", L"exit /b 0"},
         {{0, L"@", Kind::keyword}, {0, L"echo", Kind::type}, {0, L"off", Kind::keyword},
          {1, L"setlocal", Kind::type}, {1, L"enabledelayedexpansion", Kind::keyword},
          {2, L"rem ---- build script ----", Kind::comment}, {3, L":: another comment", Kind::comment},
          {4, L"set", Kind::type}, {4, L"OUT", Kind::property}, {4, L"%~dp0", Kind::function},
          {4, L"build", Kind::string}, {5, L"set", Kind::type}, {5, L"/a", Kind::property},
          {5, L"COUNT", Kind::property}, {5, L"1", Kind::number}, {6, L"if", Kind::keyword},
          {6, L"not", Kind::keyword}, {6, L"exist", Kind::keyword}, {6, L"%OUT%", Kind::function},
          {6, L"mkdir", Kind::type}, {7, L"for", Kind::keyword}, {7, L"%%i", Kind::function},
          {7, L"in", Kind::keyword}, {7, L"do", Kind::keyword}, {7, L"echo", Kind::type},
          {8, L"call", Kind::keyword}, {8, L":log", Kind::function}, {8, L"%1", Kind::function},
          {9, L"copy", Kind::type}, {10, L"if", Kind::keyword}, {10, L"errorlevel", Kind::keyword},
          {10, L"goto", Kind::keyword}, {10, L":fail", Kind::function}, {11, L"echo", Kind::type},
          {11, L"!COUNT!", Kind::function}, {12, L"goto", Kind::keyword}, {12, L":eof", Kind::function},
          {13, L":log", Kind::function}, {14, L"exit", Kind::keyword}, {14, L"/b", Kind::property},
          {14, L"0", Kind::number}}},
        {".cmd", {L"if \"%1\"==\"\" (", L"    echo no argument",  L") else (", L"    echo got %*", L")"},
         {{0, L"if", Kind::keyword}, {0, L"==", Kind::keyword}, {1, L"echo", Kind::type},
          {1, L"no argument", Kind::plain}, {2, L"else", Kind::keyword}, {3, L"%*", Kind::function}}},
    });
}

EVE_TEST(text_lexer_plain_text_documents) {
    run({
        {".txt",
         {L"Project Title", L"=============", L"", L"Author: Jane Doe <jane@example.com>",
          L"Homepage: https://example.org/tool.", L"", L"INSTALLATION", L"",
          L"- Run the installer, then see \"the docs\" for 3 options.", L"1. Unpack archive.zip",
          L"TODO: write more documentation", L"# a comment-like line", L"----------",
          L"Version 2.0 released on 2024-05-01 (see www.example.org).", L"Auteur : Jean",
          L"This is just a sentence."},
         {{0, L"Project Title", Kind::heading}, {1, L"=============", Kind::muted}, {3, L"Author", Kind::property},
          {3, L"jane@example.com", Kind::link}, {4, L"Homepage", Kind::property},
          {4, L"https://example.org/tool", Kind::link}, {6, L"INSTALLATION", Kind::heading},
          {8, L"-", Kind::property}, {8, L"\"the docs\"", Kind::string}, {8, L"3", Kind::number},
          {9, L"1.", Kind::property}, {10, L"TODO", Kind::keyword}, {11, L"# a comment-like line", Kind::comment},
          {12, L"----------", Kind::muted}, {13, L"2.0", Kind::number}, {13, L"2024-05-01", Kind::number},
          {13, L"www.example.org", Kind::link}, {14, L"Auteur", Kind::property}, {15, L"sentence", Kind::plain}}},
    });
    // Sentence punctuation and an unmatched bracket stay out of a link; a bracket pair inside it stays in.
    const auto linked = [](std::wstring_view text) {
        const auto spans = lex(".txt", {text});
        for (const auto& span : spans[0])
            if (span.kind == Kind::link) return std::wstring(text.substr(span.start, span.length));
        return std::wstring();
    };
    CHECK(linked(L"(see https://example.org/a_(b)).") == L"https://example.org/a_(b)");
    CHECK(linked(L"Mail me: bob@example.org, thanks") == L"bob@example.org");
    CHECK(linked(L"the @handle and a user@host").empty());
    CHECK(kind(".txt", {L"x = a@b"}, 0, L"a@b") == Kind::plain);
}

EVE_TEST(text_lexer_document_languages) {
    run({
        {".rst",
         {L"Title", L"=====", L"", L".. note:: Remember", L"", L"Some *emphasis* and ``literal`` with :ref:`target`.",
          L"", L"::", L"", L"    literal block", L"", L"- item"},
         {{0, L"Title", Kind::heading}, {3, L"..", Kind::keyword}, {5, L"``literal``", Kind::string},
          {5, L":ref:", Kind::property}, {9, L"literal", Kind::string}, {11, L"-", Kind::keyword}}},
        {".adoc",
         {L"= Document Title", L"Author Name", L"", L"== Section", L"", L"NOTE: careful", L"", L"[source,ruby]", L"----",
          L"puts 'hi'", L"----", L"* item with *bold* text", L"// comment"},
         {{0, L"Document Title", Kind::heading}, {3, L"Section", Kind::heading}, {5, L"NOTE:", Kind::keyword},
          {7, L"[source,ruby]", Kind::function}, {9, L"puts", Kind::keyword}, {11, L"*", Kind::keyword},
          {12, L"// comment", Kind::comment}}},
        {".tex",
         {L"\\documentclass{article}", L"\\usepackage{amsmath} % preamble", L"\\begin{document}", L"\\section{Intro}",
          L"Text with $x^2 + y^2$ math and \\textbf{bold}.", L"\\end{document}"},
         {{0, L"\\documentclass", Kind::keyword}, {1, L"% preamble", Kind::comment}, {2, L"\\begin", Kind::keyword},
          {3, L"Intro", Kind::heading}, {4, L"$x^2 + y^2$", Kind::number}, {5, L"\\end", Kind::keyword}}},
        {".bib",
         {L"@article{knuth84,", L"  author = {Donald Knuth},", L"  title = \"Literate Programming\",", L"  year = 1984",
          L"}", L"@comment{ignored}"},
         {{0, L"@article", Kind::keyword}, {0, L"knuth84", Kind::type}, {1, L"author", Kind::property},
          {1, L"Donald Knuth", Kind::string}, {2, L"\"Literate Programming\"", Kind::string}, {3, L"1984", Kind::number}}},
        {".org",
         {L"#+TITLE: Notes", L"* TODO Write the report :work:urgent:", L"** DONE Ship it", L"   :PROPERTIES:",
          L"   :ID: 123", L"   :END:", L"#+BEGIN_SRC python", L"def f(): pass", L"#+END_SRC",
          L"See [[https://orgmode.org][the site]] and =verbatim= text. # not a comment", L"# real comment"},
         {{0, L"#+TITLE:", Kind::keyword}, {1, L"TODO", Kind::removed}, {1, L"Write the report", Kind::heading},
          {1, L":work:urgent:", Kind::type}, {2, L"DONE", Kind::added}, {3, L":PROPERTIES:", Kind::keyword},
          {6, L"#+BEGIN_SRC", Kind::keyword}, {7, L"def", Kind::keyword}, {8, L"#+END_SRC", Kind::keyword},
          {9, L"[[https://orgmode.org][the site]]", Kind::function}, {10, L"# real comment", Kind::comment}}},
        {".md",
         {L"---", L"title: Demo", L"---", L"# Heading", L"Setext", L"======", L"> quote", L"- [x] done", L"`code` and **bold**"},
         {{1, L"title", Kind::property}, {3, L"Heading", Kind::heading}, {4, L"Setext", Kind::heading},
          {8, L"`code`", Kind::string}}},
    });
}

EVE_TEST(text_lexer_subtitle_formats) {
    run({
        {".srt", {L"1", L"00:01:02,500 --> 00:01:05,000", L"<i>Hello</i> {\\an8}there"},
         {{0, L"1", Kind::comment}, {1, L"00:01:02,500", Kind::number}, {2, L"<i>", Kind::keyword},
          {2, L"{\\an8}", Kind::function}}},
        {".vtt", {L"WEBVTT", L"", L"NOTE a remark", L"", L"00:01.000 --> 00:02.000 align:start", L"<v Bob>Hi"},
         {{0, L"WEBVTT", Kind::heading}, {2, L"NOTE a remark", Kind::comment}, {4, L"00:01.000", Kind::number}}},
        {".ass",
         {L"[Script Info]", L"Title: Demo", L"[Events]", L"Format: Layer, Start, End, Style, Text",
          L"Dialogue: 0,0:00:01.00,0:00:03.50,Default,,0,0,0,,{\\i1}Hello\\Nworld"},
         {{0, L"[Script Info]", Kind::heading}, {1, L"Title:", Kind::property}, {4, L"Dialogue:", Kind::property},
          {4, L"0:00:01.00", Kind::number}, {4, L"{\\i1}", Kind::function}, {4, L"\\N", Kind::keyword}}},
        {".sub", {L"{0}{25}Hello|World", L"{50}{100}Second"},
         {{0, L"{0}{25}", Kind::number}, {1, L"{50}{100}", Kind::number}}},
        {".lrc", {L"[ti:Song]", L"[ar:Artist]", L"[00:12.00]Line one", L"[00:15.50][00:20.00]<00:15.50>Word"},
         {{0, L"[ti:", Kind::property}, {1, L"[ar:", Kind::property}, {2, L"[00:12.00]", Kind::number},
          {3, L"[00:15.50]", Kind::number}, {3, L"<00:15.50>", Kind::number}}},
    });
}

EVE_TEST(text_lexer_diff_flavour) {
    run({{".patch",
          {L"From 1a2b3c Mon Sep 17 00:00:00 2001", L"diff --git a/x.c b/x.c", L"index 83db48f..bf2a3e1 100644",
           L"--- a/x.c", L"+++ b/x.c", L"@@ -1,3 +1,4 @@ int main()", L" context", L"-old", L"+new", L"\\ No newline at end of file",
           L"Binary files a/p.png and b/p.png differ"},
          {{1, L"diff", Kind::heading}, {2, L"index", Kind::heading}, {3, L"--- a/x.c", Kind::heading},
           {4, L"+++ b/x.c", Kind::heading}, {5, L"@@ -1,3 +1,4 @@", Kind::function}, {7, L"old", Kind::removed},
           {8, L"new", Kind::added}, {9, L"No newline", Kind::comment}, {10, L"Binary", Kind::comment}}}});
}

EVE_TEST(text_lexer_hardware_and_legacy_languages) {
    run({
        {".v",
         {L"`timescale 1ns/1ps", L"module counter #(parameter N = 8) (input wire clk, output reg [N-1:0] q);",
          L"  // count up", L"  always @(posedge clk) begin", L"    q <= q + 1;", L"  end",
          L"  initial $display(\"done %d\", q);", L"endmodule"},
         {{0, L"timescale", Kind::keyword}, {0, L"1ns", Kind::number}, {1, L"module", Kind::keyword},
          {1, L"counter", Kind::type}, {1, L"parameter", Kind::keyword}, {1, L"input", Kind::keyword},
          {1, L"reg", Kind::keyword}, {2, L"// count up", Kind::comment}, {3, L"always", Kind::keyword},
          {3, L"posedge", Kind::keyword}, {3, L"begin", Kind::keyword}, {4, L"1", Kind::number},
          {6, L"initial", Kind::keyword}, {6, L"$display", Kind::property}, {6, L"\"done %d\"", Kind::string},
          {7, L"endmodule", Kind::keyword}}},
        {".vhd",
         {L"library ieee;", L"entity counter is",
          L"  port (clk : in std_logic; q : out std_logic_vector(7 downto 0)); -- outputs", L"end entity;",
          L"architecture rtl of counter is", L"  signal cnt : unsigned(7 downto 0) := x\"00\";",
          L"    if rising_edge(clk) then cnt <= cnt + 1; end if;"},
         {{0, L"library", Kind::keyword}, {1, L"entity", Kind::keyword}, {2, L"port", Kind::keyword},
          {2, L"std_logic", Kind::type}, {2, L"std_logic_vector", Kind::type}, {2, L"downto", Kind::keyword},
          {2, L"-- outputs", Kind::comment}, {4, L"architecture", Kind::keyword}, {4, L"of", Kind::keyword},
          {5, L"signal", Kind::keyword}, {5, L"unsigned", Kind::type}, {5, L"\"00\"", Kind::string},
          {6, L"rising_edge", Kind::function}, {6, L"then", Kind::keyword}}},
        {".sol",
         {L"// SPDX-License-Identifier: MIT", L"pragma solidity ^0.8.20;", L"contract Vault is Ownable {",
          L"    mapping(address => uint256) public balances;", L"    event Deposit(address indexed from, uint256 amount);",
          L"    function deposit() external payable {", L"        require(msg.value > 0, \"empty\");"},
         {{0, L"// SPDX-License-Identifier: MIT", Kind::comment}, {1, L"pragma", Kind::keyword},
          {1, L"0.8.20", Kind::number}, {2, L"contract", Kind::keyword}, {2, L"Vault", Kind::type},
          {2, L"is", Kind::keyword}, {3, L"mapping", Kind::keyword}, {3, L"address", Kind::type},
          {3, L"uint256", Kind::type}, {3, L"public", Kind::keyword}, {4, L"event", Kind::keyword},
          {4, L"Deposit", Kind::function}, {4, L"indexed", Kind::keyword}, {5, L"function", Kind::keyword},
          {5, L"deposit", Kind::function}, {5, L"payable", Kind::keyword}, {6, L"require", Kind::keyword},
          {6, L"msg", Kind::keyword}, {6, L"\"empty\"", Kind::string}}},
        {".f90",
         {L"program hello", L"  implicit none", L"  integer :: i, n = 10   ! loop bound", L"  real(kind=8) :: total",
          L"  do i = 1, n", L"     total = total + 0.5d0", L"  end do", L"  print *, 'Total:', total",
          L"      WRITE (*,*) 'X'", L"  flag = .true.", L"end program hello"},
         {{0, L"program", Kind::keyword}, {1, L"implicit", Kind::keyword}, {2, L"integer", Kind::type},
          {2, L"10", Kind::number}, {2, L"! loop bound", Kind::comment}, {3, L"real", Kind::type},
          {4, L"do", Kind::keyword}, {5, L"0.5d0", Kind::number}, {6, L"end", Kind::keyword},
          {7, L"print", Kind::keyword}, {7, L"'Total:'", Kind::string}, {8, L"WRITE", Kind::keyword},
          {9, L"true", Kind::keyword}}},
        {".pas",
         {L"program Demo;", L"uses SysUtils;", L"{ counts to ten }", L"var", L"  I: Integer;",
          L"  for I := 1 to 10 do // loop", L"    Msg := 'It''s ' + IntToStr(I);", L"  WriteLn(Msg);", L"end."},
         {{0, L"program", Kind::keyword}, {0, L"Demo", Kind::type}, {1, L"uses", Kind::keyword},
          {2, L"{ counts to ten }", Kind::comment}, {3, L"var", Kind::keyword}, {4, L"Integer", Kind::type},
          {5, L"for", Kind::keyword}, {5, L"to", Kind::keyword}, {5, L"10", Kind::number},
          {5, L"// loop", Kind::comment}, {6, L"'It'", Kind::string}, {6, L"IntToStr", Kind::function},
          {7, L"WriteLn", Kind::function}, {8, L"end", Kind::keyword}}},
        {".adb",
         {L"with Ada.Text_IO; use Ada.Text_IO;", L"procedure Hello is", L"   Count : Integer := 0; -- counter",
          L"begin", L"   for I in 1 .. 3 loop", L"      Put_Line (\"Hello\");", L"   end loop;"},
         {{0, L"with", Kind::keyword}, {0, L"use", Kind::keyword}, {1, L"procedure", Kind::keyword},
          {2, L"Integer", Kind::type}, {2, L"0", Kind::number}, {2, L"-- counter", Kind::comment},
          {3, L"begin", Kind::keyword}, {4, L"for", Kind::keyword}, {4, L"loop", Kind::keyword},
          {4, L"3", Kind::number}, {5, L"\"Hello\"", Kind::string}, {6, L"end", Kind::keyword}}},
    });
}

EVE_TEST(text_lexer_scripting_and_infrastructure_languages) {
    run({
        {".tcl",
         {L"# greet", L"proc greet {name} {", L"    set msg \"Hello, $name\"", L"    puts $msg",
          L"    if {[string length $name] > 3} { return 1 }", L"}"},
         {{0, L"# greet", Kind::comment}, {1, L"proc", Kind::keyword}, {1, L"greet", Kind::function},
          {2, L"set", Kind::keyword}, {2, L"\"Hello, $name\"", Kind::string}, {3, L"puts", Kind::keyword},
          {3, L"$msg", Kind::property}, {4, L"if", Kind::keyword}, {4, L"string", Kind::keyword},
          {4, L"$name", Kind::property}, {4, L"3", Kind::number}}},
        {".awk",
         {L"BEGIN { FS = \",\" }", L"# sum the second column", L"{ total += $2; count++ }",
          L"END { printf \"%d %.2f\\n\", NR, total / count }"},
         {{0, L"BEGIN", Kind::keyword}, {0, L"FS", Kind::type}, {0, L"\",\"", Kind::string},
          {1, L"# sum the second column", Kind::comment}, {2, L"$2", Kind::property}, {3, L"END", Kind::keyword},
          {3, L"printf", Kind::keyword}, {3, L"NR", Kind::type}}},
        {".coffee",
         {L"# square a list", L"class Animal extends Base", L"  constructor: (@name) ->",
          L"  speak: -> console.log \"#{@name} moves\" unless @silent", L"numbers = [1, 2, 3] if true"},
         {{0, L"# square a list", Kind::comment}, {1, L"class", Kind::keyword}, {1, L"Animal", Kind::type},
          {1, L"extends", Kind::keyword}, {1, L"Base", Kind::type}, {2, L"@name", Kind::function},
          {3, L"\"#{@name} moves\"", Kind::string}, {3, L"unless", Kind::keyword}, {4, L"1", Kind::number},
          {4, L"if", Kind::keyword}, {4, L"true", Kind::keyword}}},
        {".bicep",
         {L"param location string = resourceGroup().location", L"@description('Storage name')",
          L"resource stg 'Microsoft.Storage/storageAccounts@2023-01-01' = {", L"  name: name // account", L"}"},
         {{0, L"param", Kind::keyword}, {0, L"string", Kind::type}, {0, L"resourceGroup", Kind::function},
          {1, L"@description", Kind::function}, {1, L"'Storage name'", Kind::string}, {2, L"resource", Kind::keyword},
          {2, L"'Microsoft.Storage/storageAccounts@2023-01-01'", Kind::string}, {3, L"// account", Kind::comment}}},
        {".rego",
         {L"package authz", L"import future.keywords.if", L"default allow := false", L"# admins may do anything",
          L"allow if {", L"    input.user.role == \"admin\"", L"}"},
         {{0, L"package", Kind::keyword}, {1, L"import", Kind::keyword}, {2, L"default", Kind::keyword},
          {2, L"false", Kind::keyword}, {3, L"# admins may do anything", Kind::comment}, {4, L"if", Kind::keyword},
          {5, L"\"admin\"", Kind::string}}},
        {".cue",
         {L"package config", L"port: int & >1024 // lowest", L"name: \"demo\""},
         {{0, L"package", Kind::keyword}, {1, L"port", Kind::property}, {1, L"int", Kind::type},
          {1, L"// lowest", Kind::comment}, {2, L"\"demo\"", Kind::string}}},
        {".service",
         {L"[Unit]", L"Description=Demo daemon ; note", L"[Service]", L"ExecStart=/usr/bin/demo --port 80"},
         {{0, L"[Unit]", Kind::heading}, {1, L"Description", Kind::property}, {1, L"; note", Kind::comment},
          {2, L"[Service]", Kind::heading}, {3, L"ExecStart", Kind::property}}},
        {".url",
         {L"[InternetShortcut]", L"URL=https://example.com/docs?page=2"},
         {{0, L"[InternetShortcut]", Kind::heading}, {1, L"URL", Kind::property},
          {1, L"https://example.com/docs?page=2", Kind::string}}},
        {".bashrc",
         {L"# aliases", L"export PATH=\"$HOME/bin:$PATH\"", L"alias ll='ls -la'"},
         {{0, L"# aliases", Kind::comment}, {1, L"export", Kind::keyword}, {1, L"\"$HOME/bin:$PATH\"", Kind::string},
          {2, L"alias", Kind::keyword}, {2, L"'ls -la'", Kind::string}}},
        {".jsonnet",
         {L"{", L"  \"name\": \"demo\",", L"  \"ok\": true", L"}"},
         {{1, L"\"name\"", Kind::property}, {1, L"\"demo\"", Kind::string}, {2, L"true", Kind::keyword}}},
        {".cppm",
         {L"export module demo;", L"template <class T> concept small = sizeof(T) < 8;"},
         {{0, L"export", Kind::keyword}, {1, L"template", Kind::keyword}, {1, L"concept", Kind::keyword}}},
        {".cr",
         {L"class Greeter", L"  def hello(name : String)", L"    puts \"Hi #{name}\"  # say hi", L"  end", L"end"},
         {{0, L"class", Kind::keyword}, {1, L"def", Kind::keyword}, {2, L"puts", Kind::keyword},
          {2, L"# say hi", Kind::comment}, {3, L"end", Kind::keyword}}},
        {".elm",
         {L"module Main exposing (main)", L"-- entry point", L"main = text \"hi\""},
         {{0, L"module", Kind::keyword}, {1, L"-- entry point", Kind::comment}, {2, L"\"hi\"", Kind::string}}},
        {".rc",
         {L"#include \"resource.h\"", L"IDI_MAIN ICON \"app.ico\" // icon"},
         {{0, L"#include", Kind::keyword}, {1, L"\"app.ico\"", Kind::string}, {1, L"// icon", Kind::comment}}},
    });
}

EVE_TEST(text_lexer_covers_every_added_extension) {
    // Each of these resolves to a real grammar; only the languages without one (.kdl) stay uncoloured.
    constexpr std::string_view coloured[]{
        ".es6", ".gs", ".code-workspace", ".sublime-project", ".babelrc", ".eslintrc", ".swcrc", ".avsc", ".arb",
        ".tfstate", ".jsonnet", ".libsonnet", ".cue", ".ron", ".hjson", ".bicep", ".rego", ".prettierrc", ".stylelintrc",
        ".clang-format", ".clang-tidy", ".yamllint", ".bzl", ".bazel", ".star", ".wsgi", ".pyx", ".pxd", ".gyp", ".gn",
        ".cr", ".bashrc", ".zshrc", ".bash_profile", ".zprofile", ".zshenv", ".profile", ".bash_aliases", ".command",
        ".url", ".hgrc", ".pylintrc", ".flake8", ".pypirc", ".wgetrc", ".curlrc", ".service", ".socket", ".timer", ".sln",
        ".config", ".jsp", ".asp", ".aspx", ".ascx", ".master", ".cshtml", ".vbhtml", ".razor", ".phtml", ".hbs",
        ".handlebars", ".mustache", ".twig", ".liquid", ".njk", ".jinja", ".jinja2", ".j2", ".ejs", ".tpl", ".ftl",
        ".wsdl", ".xib", ".storyboard", ".nuspec", ".opml", ".rdf", ".owl", ".xliff", ".xlf", ".slnx", ".manifest",
        ".appxmanifest", ".vsixmanifest", ".wxs", ".wxi", ".wixproj", ".proj", ".ruleset", ".pubxml", ".natvis", ".vsct",
        ".vstemplate", ".dgml", ".edmx", ".wsf", ".hta", ".ps1xml", ".psc1", ".fodt", ".fods", ".fodp", ".fodg", ".eex",
        ".heex", ".leex", ".drawio", ".pcss", ".postcss", ".c++", ".h++", ".cppm", ".ixx", ".tpp", ".tcc", ".txx", ".rc",
        ".rc2", ".idl", ".odl", ".csx", ".cake", ".bas", ".vba", ".luau", ".rockspec", ".phps", ".php5", ".php7", ".pod",
        ".psgi", ".plx", ".psql", ".pgsql", ".plsql", ".tsql", ".hql", ".cql", ".ddl", ".dml", ".geom", ".tesc", ".tese",
        ".compute", ".fsh", ".vsh", ".glslf", ".glslv", ".cginc", ".hlsli", ".shader", ".usf", ".ush", ".lsp", ".fnl",
        ".elm", ".purs", ".coffee", ".litcoffee", ".v", ".sv", ".svh", ".vh", ".sol", ".f90", ".f95", ".f03", ".f08", ".f",
        ".for", ".fpp", ".pas", ".dpr", ".lpr", ".ada", ".adb", ".ads", ".vhd", ".vhdl", ".tcl", ".tk", ".awk", ".nfo",
        ".diz", ".1st", ".vcf", ".vcs", ".eml", ".mdown", ".mkd", ".mkdn", ".mdwn", ".rmd", ".qmd", ".xhtml", ".xht"};
    std::string missing;
    for (const auto ext : coloured)
        if (!syntax::highlighted(ext)) missing += std::string(ext) + ' ';
    if (!missing.empty()) throw std::runtime_error("no grammar for: " + missing);
    CHECK(!syntax::highlighted(".kdl"));
    CHECK(HandlerRegistry{}.lookup(".kdl") != nullptr);
}

EVE_TEST(text_lexer_sidecar_and_tool_formats) {
    run({
        {".po", {L"# translator note", L"msgid \"Hello\"", L"msgstr \"Bonjour\""},
         {{0, L"# translator note", Kind::comment}, {1, L"msgid", Kind::keyword}, {1, L"\"Hello\"", Kind::string},
          {2, L"msgstr", Kind::keyword}}},
        {".http", {L"### list the users", L"GET https://api.example.com/users HTTP/1.1"},
         {{0, L"### list the users", Kind::comment}, {1, L"GET", Kind::keyword}}},
        {".pbxproj", {L"// !$*UTF8*$!", L"objectVersion = 56; /* build */"},
         {{0, L"// !$*UTF8*$!", Kind::comment}, {1, L"56", Kind::number}, {1, L"/* build */", Kind::comment}}},
        {".strings", {L"/* Greeting */", L"\"hello\" = \"Hello\";"},
         {{0, L"/* Greeting */", Kind::comment}, {1, L"\"hello\"", Kind::string}}},
        {".qml", {L"import QtQuick 2.15", L"Rectangle { width: 100 } // box"},
         {{0, L"import", Kind::keyword}, {1, L"// box", Kind::comment}}},
        {".vala", {L"public class Foo : Object { } // demo"}, {{0, L"public", Kind::keyword}, {0, L"// demo", Kind::comment}}},
        {".csh", {L"set name = world # greet"}, {{0, L"set", Kind::keyword}, {0, L"# greet", Kind::comment}}},
        {".agda", {L"-- a comment", L"data Bool : Set where"}, {{0, L"-- a comment", Kind::comment}}},
        {".wat", {L"(module ;; a comment"}, {{0, L";; a comment", Kind::comment}}},
        {".thrift", {L"struct User { 1: string name } // t"}, {{0, L"// t", Kind::comment}}},
        {".pssc", {L"@{ SessionType = 'RestrictedRemoteServer' }"}, {{0, L"'RestrictedRemoteServer'", Kind::string}}},
        {".m3u", {L"#EXTM3U", L"#EXTINF:123,Artist - Title"}, {{0, L"#EXTM3U", Kind::comment}, {1, L"#EXTINF", Kind::comment}}},
        {".npmignore", {L"# build output", L"dist/"}, {{0, L"# build output", Kind::comment}}},
    });
    // Markup sidecars are coloured like the other XML files.
    constexpr std::string_view markup[]{".xmp", ".aae", ".entitlements", ".msc", ".vcproj", ".ui", ".iml", ".admx", ".gml",
                                        ".tcx", ".xspf", ".opf", ".ttml", ".smi", ".qrc"};
    for (const auto ext : markup)
        CHECK(kind(ext, {L"<x:xmpmeta xmlns:x=\"adobe:ns:meta/\">", L"</x:xmpmeta>"}, 0, L"\"adobe:ns:meta/\"") == Kind::string);
    constexpr std::string_view coloured[]{".vsconfig", ".asmdef", ".uproject", ".uplugin", ".adm", ".pkgdef", ".pls", ".tscn",
                                          ".tres", ".inf", ".gitconfig", ".pro", ".pri", ".csh", ".tcsh", ".mof", ".scad",
                                          ".vapi", ".gvy", ".gsh", ".raku", ".rakumod", ".p6", ".nims", ".nimble", ".idr",
                                          ".lean", ".sml", ".wast", ".fbs", ".avdl", ".smithy", ".gdshader", ".psrc", ".dtx",
                                          ".bbl", ".ltx", ".xcconfig", ".textile", ".wiki", ".creole", ".mediawiki", ".ris",
                                          ".nbib", ".enw", ".sbv", ".nvmrc", ".m3u8", ".rest", ".pot", ".htaccess", ".yarnrc"};
    std::string missing;
    for (const auto ext : coloured)
        if (!syntax::highlighted(ext)) missing += std::string(ext) + ' ';
    if (!missing.empty()) throw std::runtime_error("no grammar for: " + missing);
    // The editors and template languages without a grammar are still registered, shown as plain text.
    for (const std::string_view ext : {".applescript", ".ahk", ".au3", ".vim", ".vimrc", ".haml", ".slim", ".pug", ".jade",
                                       ".marko", ".tmpl", ".gotmpl", ".pov"}) {
        CHECK(!syntax::highlighted(ext));
        CHECK(HandlerRegistry{}.lookup(ext) != nullptr);
    }
}

EVE_TEST(text_lexer_state_survives_copy_and_skim) {
    // A copied lexer continues a block comment exactly as the original does, and skim() keeps the carried state.
    const auto& grammar = syntax::grammarFor(".c");
    syntax::Lexer lexer(grammar);
    std::vector<syntax::Span> spans;
    lexer.line(L"int a; /* open", spans);
    syntax::Lexer copy = lexer;
    spans.clear();
    copy.line(L"still comment", spans);
    CHECK(spans.size() == 1 && spans[0].kind == Kind::comment);
    lexer.skim(L"more");
    lexer.skim(L"close */ int b;");
    spans.clear();
    lexer.line(L"int c; // done", spans);
    CHECK(!spans.empty() && spans[0].kind == Kind::type);
    // Plain code lines carry nothing, so they are skipped; a line that opens a comment is not.
    syntax::Lexer fresh(grammar);
    CHECK(fresh.carries(L"/* x"));
    fresh.skim(L"int y; /* x");
    CHECK(fresh.carries(L"anything"));
    fresh.skim(L"*/");
    CHECK(!fresh.carries(L"int z;"));
    // Python triple quotes and markdown fences survive the same way.
    CHECK(kind(".py", {L"s = \"\"\"doc", L"line two", L"end\"\"\" # c"}, 1, L"line") == Kind::string);
    CHECK(kind(".md", {L"```rust", L"let x = 1;", L"```"}, 1, L"let") == Kind::keyword);
    CHECK(kind(".md", {L"```rust", L"let x = 1;", L"```", L"let y"}, 3, L"let") == Kind::plain);
}
