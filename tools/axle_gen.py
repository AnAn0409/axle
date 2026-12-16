#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""axle-gen — interface-definition-driven code generator (the product entry point).

Source of truth: OpenAPI 3 (JSON zero-dep; YAML needs PyYAML). Per-operation
`x-axle-kind: sync|sse|async` (default sync), `x-axle-deadline-ms` (async). Interface-definition-level
`x-axle-executor` names the bounded executor group (default: --name).

Model: one processor class per command/resource (path), in its own file, with a handler per HTTP
method it supports (get / post / del / put / patch). All processors share a user-owned <Name>Store
(shared business state), constructor-injected. You fill handler bodies + the shared store + the
<name>_extend(Server&) escape-hatch hook (auth / special endpoints).

Layout (headers and sources in separate folders):
  include/<name>_store.h           shared store skeleton              (USER-owned, first-gen)
  include/<resource>_processor.h   one processor per command          (USER-owned, first-gen)
  include/<name>_dto.gen.h         DTO structs                        (generator-owned, regen)
  include/<name>_routes.gen.h      route table declaration            (generator-owned, regen)
  src/<resource>_processor.cpp     processor handler stubs            (USER-owned, first-gen)
  src/<name>_routes.gen.cpp        route table wiring processors       (generator-owned, regen)
  src/<name>_extend.cpp         escape-hatch hook                   (USER-owned, first-gen)

Commands:
  axle_gen.py CONTRACT --name svc --out DIR [--init]
  axle_gen.py CONTRACT --name svc --out DIR --check         CI gate: validation + dup-path + drift
  axle_gen.py CONTRACT --name svc --out DIR --emit-missing  print handlers missing from skeleton

The generator NEVER edits main / CMakeLists. Drift closes via compile error (gen table references
a handler the skeleton lacks) + --check (forgot to regen).
"""
import argparse
import json
import os
import re
import sys


def die(msg):
    sys.exit(f"axle-gen: error: {msg}")


def load_contract(path):
    try:
        with open(path, "r", encoding="utf-8") as f:
            text = f.read()
    except OSError as e:
        die(f"cannot read interface definition: {e}")
    try:
        if path.endswith((".yaml", ".yml")):
            try:
                import yaml  # optional dev dependency
            except ImportError:
                die("YAML interface definition needs PyYAML (pip install pyyaml), or use JSON")
            doc = yaml.safe_load(text)
        else:
            doc = json.loads(text)
    except Exception as e:
        die(f"malformed interface definition: {e}")
    if not isinstance(doc, dict):
        die("interface definition root must be an object")
    return doc


def validate_name(name):
    if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", name):
        die(f"--name '{name}' is not a valid C++ identifier")


def resource_name(path):
    segs = [re.sub(r"[{}]", "", s) for s in path.strip("/").split("/") if s]
    joined = re.sub(r"[^A-Za-z0-9_]", "_", "_".join(segs) or "root")  # kebab/dot/etc -> _
    name = "".join(w.capitalize() for w in joined.split("_") if w) or "Root"
    if name[0].isdigit():
        name = "R" + name  # C++ identifier cannot start with a digit
    return name


def snake(camel):
    return re.sub(r"(?<!^)(?=[A-Z])", "_", camel).lower()


def verb(method):
    return "del" if method == "DELETE" else method.lower()


def proc_base(path):
    return snake(resource_name(path)) + "_processor"


def collect(doc):
    paths = doc.get("paths")
    if paths is None:
        die("interface definition has no 'paths'")
    if not isinstance(paths, dict):
        die("'paths' must be an object")
    resources, seen = {}, {}
    for path, item in paths.items():
        if not isinstance(item, dict):
            die(f"path item for '{path}' must be an object")
        for method in ("get", "post", "put", "delete", "patch"):
            op = item.get(method)
            if not op:
                continue
            if not isinstance(op, dict):
                die(f"operation {method.upper()} {path} must be an object")
            norm = re.sub(r"\{[^}]+\}", "{}", path)
            key = (method.upper(), norm)
            if key in seen:
                die(f"duplicate path pattern {method.upper()} {path} (collides with {seen[key]})")
            seen[key] = path
            kind = op.get("x-axle-kind", "sync")
            if kind not in ("sync", "sse", "async"):
                die(f"{method.upper()} {path}: x-axle-kind must be sync|sse|async (got '{kind}')")
            if kind == "sse" and method != "get":
                die(f"{method.upper()} {path}: sse operations must be GET")
            try:
                deadline = int(op.get("x-axle-deadline-ms", 2000))
            except (TypeError, ValueError):
                die(f"{method.upper()} {path}: x-axle-deadline-ms must be an integer")
            if deadline <= 0:
                die(f"{method.upper()} {path}: x-axle-deadline-ms must be > 0")
            resources.setdefault(path, {})[method.upper()] = {
                "kind": kind, "deadline": deadline,
                "in": op.get("x-axle-in"), "out": op.get("x-axle-out")}
    schemas = (doc.get("components") or {}).get("schemas") or {}
    executor = doc.get("x-axle-executor")
    # Resource-name uniqueness: case / trailing-slash / kebab can normalize to the same name.
    rnames = {}
    for path in resources:
        rn = resource_name(path)
        if rn in rnames:
            die(f"resource name collision: '{path}' and '{rnames[rn]}' both map to {rn}Processor")
        rnames[rn] = path
    # x-axle-in / x-axle-out must reference declared schemas.
    for path, methods in resources.items():
        for method, info in methods.items():
            for key in ("in", "out"):
                ref = info[key]
                if ref is not None and ref not in schemas:
                    die(f"{method} {path}: x-axle-{key} '{ref}' is not a declared schema")
    return resources, schemas, executor


CPP_TYPE = {"string": "std::string", "integer": "std::int64_t", "number": "double",
            "boolean": "bool"}


def ref_name(ref):
    return ref.rsplit("/", 1)[-1] if isinstance(ref, str) else None


def schema_refs(schema):
    refs = set()

    def walk(p):
        if isinstance(p, dict):
            if "$ref" in p:
                rn = ref_name(p["$ref"])
                if rn:
                    refs.add(rn)
            for v in p.values():
                walk(v)
        elif isinstance(p, list):
            for v in p:
                walk(v)
    walk(schema.get("properties") or {})
    return refs


def order_schemas(schemas):
    order, visiting, done, cyclic = [], set(), set(), set()

    def visit(n):
        if n in done or n not in schemas:
            return
        if n in visiting:
            cyclic.add(n)
            return
        visiting.add(n)
        for dep in schema_refs(schemas[n]):
            visit(dep)
            if dep in cyclic:
                cyclic.add(n)
        visiting.discard(n)
        done.add(n)
        order.append(n)
    for n in schemas:
        visit(n)
    return order, cyclic


def cpp_field_type(prop, schemas, cyclic=frozenset()):
    if not isinstance(prop, dict):
        return "nlohmann::json"
    if "$ref" in prop:
        rn = ref_name(prop["$ref"])
        return rn if (rn in schemas and rn not in cyclic) else "nlohmann::json"
    t = prop.get("type")
    if t == "array":
        return f"std::vector<{cpp_field_type(prop.get('items', {}), schemas, cyclic)}>"
    if t == "object":
        return "nlohmann::json"
    return CPP_TYPE.get(t, "nlohmann::json")


def gen_dto(name, schemas):
    for sname, schema in schemas.items():
        if not isinstance(schema, dict):
            continue
        for k in (schema.get("properties") or {}):
            if not isinstance(k, str):
                die(f"schema '{sname}': property key {k!r} is not a string — YAML parses on/off/yes/no "
                    f"as booleans; quote the key (e.g. \"on\")")
    lines = ["// SPDX-License-Identifier: Apache-2.0",
             f"// GENERATED by axle-gen from {name} interface definition — DO NOT EDIT (regenerate).",
             "#pragma once", "#include <cstdint>", "#include <string>", "#include <vector>",
             "#include <nlohmann/json.hpp>", ""]
    order, cyclic = order_schemas(schemas)
    for sname in order:
        schema = schemas[sname]
        props = schema.get("properties") or {}
        if schema.get("type") != "object" or not props:
            continue
        lines.append(f"struct {sname} {{")
        for pname, prop in props.items():
            lines.append(f"  {cpp_field_type(prop, schemas, cyclic)} {pname}{{}};")
        lines.append("};")
        lines.append(f"NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE({sname}, {', '.join(props.keys())})")
        lines.append("")
    return f"include/{name}_dto.gen.h", "\n".join(lines) + "\n"


def handler_sig(v, kind, indent="  "):
    if kind == "async":
        return (f"{indent}axle::Status {v}(const axle::Request& req, "
                f"std::shared_ptr<axle::Response> res, axle::Completion& done, axle::Executor exec);")
    if kind == "sse":
        return f"{indent}void {v}(const axle::Request& req, axle::SseStream s, axle::Executor exec);"
    return f"{indent}void {v}(const axle::Request& req, axle::Response& res);"


def handler_stub(cls, v, kind, opname, info):
    parts = []
    if info.get("in"):
        parts.append("in=" + info["in"])
    if info.get("out"):
        parts.append("out=" + info["out"])
    note = ("  // DTO " + " ".join(parts) + " (req.json_as<In>() / res.json(out))\n") if parts else ""
    if kind == "async":
        return (f"axle::Status {cls}::{v}(const axle::Request&, std::shared_ptr<axle::Response>, "
                f"axle::Completion&, axle::Executor) {{\n" + note +
                f'  return axle::Status(axle::Code::kNotImplemented, "{opname} not implemented");\n}}')
    if kind == "sse":
        return (f"void {cls}::{v}(const axle::Request&, axle::SseStream s, axle::Executor) {{\n" + note +
                f'  s.send(axle::EventClass::Result, "error", R"({{"code":501,"message":"{opname} not implemented"}})");\n'
                f"  s.close();\n}}")
    return (f"void {cls}::{v}(const axle::Request&, axle::Response& res) {{\n" + note +
            f'  res.error(axle::Status(axle::Code::kNotImplemented, "{opname} not implemented"));\n}}')


def gen_store(name):
    cap = name.capitalize()
    content = ("// SPDX-License-Identifier: Apache-2.0\n"
               f"// Shared store for {name} (first-gen by axle-gen). USER-OWNED: fill shared state.\n"
               "// Injected into every processor. THREAD SAFETY: sync handlers run concurrently ->\n"
               "// guard mutable state with the mutex.\n"
               "#pragma once\n"
               f'#include "{name}_dto.gen.h"\n'
               "#include <nlohmann/json.hpp>\n"
               "#include <memory>\n#include <mutex>\n\n"
               f"struct {cap}Store {{\n"
               "  std::mutex mu;  // guard mutable state below\n"
               "  // USER: add shared business state here\n"
               f"  explicit {cap}Store(const nlohmann::json& config) {{\n"
               "    // USER: parse config into members, e.g. cfg = config.get<MyCfg>();\n"
               "    (void)config;\n"
               "  }\n"
               "};\n")
    return f"include/{name}_store.h", content


def gen_processor(name, path, methods):
    cap = name.capitalize()
    cls = resource_name(path) + "Processor"
    base = proc_base(path)
    h = ["// SPDX-License-Identifier: Apache-2.0",
         f"// Processor for {path} (first-gen by axle-gen). USER-OWNED: fill handler bodies.",
         "#pragma once", '#include "axle/axle.h"', f'#include "{name}_store.h"',
         "#include <memory>", "",
         f"class {cls} {{", " public:",
         f"  explicit {cls}(std::shared_ptr<{cap}Store> store) : store_(store) {{}}"]
    for method, info in methods.items():
        h.append(handler_sig(verb(method), info["kind"]))
    h += [" private:", f"  std::shared_ptr<{cap}Store> store_;", "};", ""]
    cpp = ["// SPDX-License-Identifier: Apache-2.0",
           f"// Processor stubs for {path} (first-gen). USER-OWNED: replace 501 stubs with business.",
           f'#include "{base}.h"', ""]
    for method, info in methods.items():
        cpp.append(handler_stub(cls, verb(method), info["kind"], f"{method} {path}", info) + "\n")
    return [(f"include/{base}.h", "\n".join(h) + "\n"),
            (f"src/{base}.cpp", "\n".join(cpp) + "\n")]


def gen_routes_header(name):
    content = ("// SPDX-License-Identifier: Apache-2.0\n"
               f"// GENERATED by axle-gen from {name} interface definition — DO NOT EDIT (regenerate).\n"
               "#pragma once\n"
               '#include "axle/axle.h"\n'
               '#include <nlohmann/json.hpp>\n\n'
               f"void register_{name}_routes_gen(axle::Server& srv, const nlohmann::json& config);\n")
    return f"include/{name}_routes.gen.h", content


def gen_routes(name, resources, executor):
    cap = name.capitalize()
    lines = ["// SPDX-License-Identifier: Apache-2.0",
             f"// GENERATED by axle-gen from {name} interface definition — DO NOT EDIT (regenerate).",
             '#include "axle/axle.h"', f'#include "{name}_store.h"']
    for path in resources:
        lines.append(f'#include "{proc_base(path)}.h"')
    lines += ["#include <memory>", "",
              f"// User-owned escape hatch (define in {name}_extend.cpp): auth / special endpoints.",
              f"extern void {name}_extend(axle::Server& srv, std::shared_ptr<{cap}Store> store);", "",
              f"void register_{name}_routes_gen(axle::Server& srv, const nlohmann::json& config) {{",
              f"  auto store = std::make_shared<{cap}Store>(config);",
              f'  auto exec = srv.executor("{executor}");']
    for path, methods in resources.items():
        cls = resource_name(path) + "Processor"
        var = cls[0].lower() + cls[1:]
        lines.append(f"  auto {var} = std::make_shared<{cls}>(store);")
        for method, info in methods.items():
            v, kind = verb(method), info["kind"]
            if kind == "async":
                lines.append(f'  srv.async_route("{method}", "{path}",')
                lines.append(f"      [{var}, exec](const axle::Request& req, std::shared_ptr<axle::Response> res,")
                lines.append(f"          axle::Completion& done) {{ return {var}->{v}(req, res, done, exec); }},")
                lines.append(f"      {info['deadline']});")
            elif kind == "sse":
                lines.append(f'  srv.sse("{path}", [{var}, exec](const axle::Request& req, axle::SseStream s) {{')
                lines.append(f"    {var}->{v}(req, s, exec);")
                lines.append("  });")
            else:
                lines.append(f'  srv.route("{method}", "{path}",')
                lines.append(f"      [{var}](const axle::Request& req, axle::Response& res) {{ {var}->{v}(req, res); }});")
    lines.append(f"  {name}_extend(srv, store);  // escape hatch: auth / special endpoints (store available)")
    lines.append("}")
    return f"src/{name}_routes.gen.cpp", "\n".join(lines) + "\n"


def gen_extend(name):
    cap = name.capitalize()
    content = ("// SPDX-License-Identifier: Apache-2.0\n"
               f"// USER-OWNED escape hatch for {name}. The generated entry calls {name}_extend(srv, store)\n"
               "// after registering interface routes. Add auth middleware / special endpoints here;\n"
               "// store holds the shared service state (read business state for /health etc.).\n"
               '#include "axle/axle.h"\n'
               f'#include "{name}_store.h"\n\n'
               f"void {name}_extend(axle::Server& srv, std::shared_ptr<{cap}Store> store) {{\n"
               "  // e.g. srv.use([](const axle::Request& req, axle::Response& res) { /* auth */ });\n"
               "  // e.g. srv.get(\"/health\", [store](const axle::Request&, axle::Response& r){ r.json({{\"ok\",true}}); });\n"
               "}\n")
    return f"src/{name}_extend.cpp", content


def gen_products(name, resources, schemas, executor):
    return [gen_dto(name, schemas), gen_routes_header(name), gen_routes(name, resources, executor)]


def gen_skeleton(name, resources):
    files = [gen_store(name)]
    for path, methods in resources.items():
        files += gen_processor(name, path, methods)
    files.append(gen_extend(name))
    return files


def write_file(out, rel, content):
    p = os.path.join(out, rel)
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "w", encoding="utf-8", newline="\n") as f:
        f.write(content)


def main():
    ap = argparse.ArgumentParser(description="axle-gen interface-definition code generator")
    ap.add_argument("contract")
    ap.add_argument("--name", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--init", action="store_true", help="also first-gen skeleton + extend hook")
    ap.add_argument("--check", action="store_true", help="CI gate: validation + dup-path + gen drift")
    ap.add_argument("--emit-missing", action="store_true")
    args = ap.parse_args()

    validate_name(args.name)
    doc = load_contract(args.contract)
    resources, schemas, executor = collect(doc)
    executor = executor or args.name
    if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", executor):
        die(f"x-axle-executor '{executor}' is not a valid identifier")

    products = gen_products(args.name, resources, schemas, executor)

    if args.emit_missing:
        missing = []
        for path, methods in resources.items():
            p = os.path.join(args.out, "include", proc_base(path) + ".h")
            text = open(p, encoding="utf-8").read() if os.path.exists(p) else ""
            cls = resource_name(path) + "Processor"
            if cls not in text:
                missing.append(cls)
            for method in methods:
                if not re.search(r"\b" + verb(method) + r"\s*\(", text):
                    missing.append(f"{cls}::{verb(method)}")
        for m in missing:
            print(f"missing: {m}")
        print(f"{len(missing)} missing declaration(s)")
        return 0

    if args.check:
        drift = []
        for rel, content in products:
            p = os.path.join(args.out, rel)
            if not os.path.exists(p):
                drift.append(f"{rel}: absent (run axle-gen)")
            elif open(p, encoding="utf-8").read() != content:
                drift.append(f"{rel}: stale (interface definition changed; regenerate)")
        if drift:
            for d in drift:
                print("CHECK FAIL:", d)
            return 1
        print("axle-gen --check: OK (valid, no dup path, gen up-to-date)")
        return 0

    for rel, content in products:
        write_file(args.out, rel, content)
        print("wrote", rel)

    if args.init:
        for rel, content in gen_skeleton(args.name, resources):
            p = os.path.join(args.out, rel)
            if os.path.exists(p):
                print("skip (user-owned, exists):", rel)
            else:
                write_file(args.out, rel, content)
                print("wrote", rel)
    return 0


if __name__ == "__main__":
    sys.exit(main())
