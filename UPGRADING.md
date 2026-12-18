# Upgrading

Breaking changes to the generated-code contract, newest first. Each names the
commit that introduced it and how to migrate an existing service.

## `<Name>Context` → `<Name>Store` (commit `21dc62d`)

The shared, constructor-injected business object was renamed `<Name>Context` →
`<Name>Store`: member `ctx_` → `store_`, header `<name>_context.h` →
`<name>_store.h`, and the extend-hook parameter `ctx` → `store`. The per-request
`axle::Ctx` / `req.ctx` is **unchanged** — the rename only removes the name
collision between the two.

Migrate an existing service either way:

**1. Regenerate** (rewrites the generated `.gen` files; your filled handler bodies
are never overwritten):

```sh
python3 tools/axle_gen.py <name>.openapi.yaml --name <name> --out .
```

**2. Hand-edit** the user-owned files (store, processors, extend hook, plugin
entry). The rename is mechanical — replace `<Name>`/`<name>` with your service
name (e.g. `Lamps`/`lamps`):

```sh
git mv include/<name>_context.h include/<name>_store.h
grep -rl '<Name>Context\|<name>_context\.h\|ctx_' include src plugin_entry.cpp \
  | xargs sed -i \
      -e 's/<Name>Context/<Name>Store/g' \
      -e 's/<name>_context\.h/<name>_store.h/g' \
      -e 's/\bctx_/store_/g'
```

Then rename the bare `ctx` extend-hook parameter and its lambda captures to
`store` **by hand** — a blind `\bctx\b` replace would also rewrite `req.ctx`
(the request context), which must stay.

**Or** keep old code compiling while you migrate with a one-line alias:

```cpp
using <Name>Context = <Name>Store;   // temporary shim; remove once migrated
```
