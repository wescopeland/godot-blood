![godot-blood — Write Godot games in Blood.](misc/assets/godot-blood-banner.png)

# Blood bindings for Godot 4

_**[API Docs]** | **[Concepts & Guide]** | **[Coming from gdext]** | **[Architecture]** | [Godot] | [Blood]_

[![Godot 4.7.2](https://img.shields.io/badge/Godot-4.7.2-478cbf?style=flat-square&labelColor=1c1e22)](https://godotengine.org)
[![Blood 0.0.23](https://img.shields.io/badge/Blood-0.0.23-c83737?style=flat-square&labelColor=1c1e22)](https://github.com/anomalyco/blood)
[![Conformance 29,256 / 29,256](https://img.shields.io/badge/Conformance-29%2C256%20%2F%2029%2C256-2ea043?style=flat-square&labelColor=1c1e22)](#development-status)
[![License MIT](https://img.shields.io/badge/License-MIT-444b54?style=flat-square&labelColor=1c1e22)](LICENSE)

**godot-blood** is a full GDExtension binding integrating the [Blood] programming language with [Godot] 4.

Write game code in Blood, compile it to a native shared library, and load it directly in Godot. Registered Blood classes appear in the editor and scene tree like native Godot classes — GDScript can call their methods, edit their Inspector properties, and connect to their signals seamlessly. Modelled on [godot-rust/gdext][gdext].

## Philosophy

The binding is an alternative to GDScript focused on **compile-time safety, explicit effects, and native speed** without garbage-collection pauses or proc-macro magic.

- **Compile-time ownership:** `RefCounted` classes and owning builtins (`GString`, `Array`, `Dictionary`, `Variant`, packed arrays) are Blood `linear` structs. Forgetting `.release()` is a compile-time error, not a runtime leak.
- **Explicit engine boundary:** Every function that crosses into Godot declares `needs { godot.Engine }`, keeping pure simulation code cleanly separated from engine calls.
- **Plain-Blood registration:** Classes, methods, default arguments, hinted Inspector properties, signals, constants, enums, and typed hash-checked `on_<virtual>` callbacks are registered with ordinary Blood functions — no macros or build-time reflection hacks.
- **Oracle-proven parity:** Every generated builtin, utility, operator, property, and engine class binding is verified directly against Godot 4.7.2 (`29,256 / 29,256` calls match Godot with zero leaks).

## Motivating example

The following Blood snippet registers a `Player` class inheriting `Node2D`, overrides `_ready` and `_process` with typed hash-checked virtual helpers, exports a ranged Inspector property, exposes a method with a default argument, emits a signal, and safely lends mutable state across a re-entrant engine call:

```blood
namespace game

pub struct Player {
    body: godot.Node2D
    speed: f64
    hitpoints: i64
}

const PLAYER: std.hot.BoxKey<Player> = godot.key<Player>()

fn Player.new() -> Player needs { godot.Engine } {
    Player {
        body: godot.Node2D.from_address(godot.this().pointer())
        speed: 120.0
        hitpoints: 100
    }
}

fn Player.ready(mut player: Player) needs { godot.Engine } {
    let body = player.body
    let marker = godot.Node2D.new()
    marker.as_node().set_name("Marker")
    godot.lend(mut player) { => body.as_node().add_child(marker) }
}

fn Player.process(mut player: Player, delta: f64) needs { godot.Engine } {
    let position = player.body.get_position()
    position.x += (player.speed * delta).to_f32()
    player.body.set_position(position)
}

fn Player.take_damage(mut player: Player, amount: i64, source: str) -> i64 needs { godot.Engine } {
    player.hitpoints -= amount
    let remaining = player.hitpoints
    godot.emit(mut player, "damaged", [godot.arg(remaining), godot.arg(source)])
    if remaining <= 0 {
        let body = player.body
        godot.lend(mut player) { => body.as_node().queue_free() }
    }
    remaining
}

@export("godot_blood_init")
pub fn init(get_proc_address: u64, handle: u64, initialization: u64) -> u8 needs { godot.Engine } {
    godot.run(get_proc_address, handle, initialization) { library =>
        library.class("Player", "Node2D", Player.new) { class =>
            class.key(PLAYER)
            godot.Node.on_ready(mut class, Player.ready)
            godot.Node.on_process(mut class, Player.process)
            class.property_hinted(
                "speed",
                godot.PROPERTY_HINT_RANGE,
                "0,500,1",
                { player => player.speed },
                { player, value => player.speed = value },
            )
            class.defaults([godot.arg("world")])
            class.method2("take_damage", "amount", "source", Player.take_damage)
            class.signal("damaged") { signal =>
                signal.argument<i64>("remaining")
                signal.argument<str>("source")
            }
        }
        library.startup() {
            godot.print("Player extension loaded")
        }
    }
}
```

<details>
<summary>Minimal <code>package.blood</code></summary>

```blood
Package {
    name: "game"
    version: "0.1.0"
    deps: [
        Dep { name: "godot", source: .Path { path: "../godot" }, allow_ffi: true }
        Dep { name: "godot_classes", source: .Path { path: "../classes" }, allow_ffi: true }
    ]
    ffi: Ffi { symbols: ["godot_blood_init"] }
}
```

</details>

## Performance

Three identical workloads implemented in GDScript, Rust (`gdext`), and Blood (`godot-blood`), each verified to produce the exact same checksum. Milliseconds, best of three runs; lower is better.

| Workload | GDScript | Rust (`gdext`) | Blood (`godot-blood`) | vs. GDScript |
|---|---:|---:|---:|---:|
| `nearest` — 1,000 agents find nearest neighbour, 20 ticks | 1,796 ms | 19.0 ms | **10.3 ms** | **175&times;** |
| `nodes` — set position of 10,000 `Node2D`s, 200 frames | 524 ms | 152.9 ms | **71.9 ms** | **7.3&times;** |
| `bulk` — compute 10,000 positions, hand over one array, 200 frames | 298 ms | **3.5 ms** | 4.3 ms | **70&times;** |

- **Pure computation (`nearest`):** **175&times;** faster than GDScript and **1.85&times;** faster than default `cargo build --release` Rust (`--opt 3` + `@overflow(wrap)` auto-vectorizes to AVX2 on Blood's default `x86-64-v3` target; Rust with `-C target-cpu=x86-64-v3` matches at ~10.0 ms).
- **Many small engine calls (`nodes`):** **7.3&times;** faster than GDScript and **2.1&times;** faster than default Rust `gdext` (~26 ns per `Node2D.set_position`), using register-only fast-path `ptrcall`s, cached class `StringName` slots, and direct GDExtension function-pointer dispatch. Blood still leads against `gdext` with `safeguards-release-disengaged` (~77 ms).
- **Bulk transfers (`bulk`):** **70&times;** faster than GDScript via single-call `Packed*Array.from_slice` (available for all 9 POD `Packed*Array` types). Best practice in Blood game code: compute in Blood and hand over packed arrays rather than calling Godot once per entity per frame.

<details>
<summary>Benchmark methodology &amp; micro-benchmarks</summary>

- Measured on an AMD Ryzen 9 3950X Linux host with Godot 4.7.2 running headless via `bench/run.sh` (results recorded in [`bench/results.json`](bench/results.json)).
- **Binding overhead:** Standalone Blood runs `nearest` in 10.7 ms and the compute half of `bulk` in 2.7 ms — the binding adds virtually zero overhead to computation.
- **Why Rust is ~0.7 ms ahead on `bulk`:** `gdext` writes directly into Godot's copy-on-write buffer via `as_mut_slice()`, whereas Blood keeps safe non-aliasing ownership and copies 80 KB per frame (~0.27 ms total across 200 frames).
- **GDScript &rarr; Blood call cost:** 99–126 ns with 1 registered class and 129–163 ns with 200 classes, vs. 121–131 ns for an equivalent method in GDScript.

</details>

## Development status

`godot-blood` is pre-1.0 and actively developed against **Godot 4.7.2** and **Blood 0.0.23**. The full Godot 4.7.2 GDExtension surface — 1,036 classes, 37 builtins, 114 utility functions, and 1,380 typed virtual callbacks — is generated and verified at three progressively stricter levels:

1. **Resolve (`17,420 / 17,420`):** The running Godot engine returns a valid function pointer for every name and hash the binding requests.
2. **Call (`29,256 / 29,256`):** Blood invokes each generated function with sample arguments and matches Godot's own GDScript oracle with zero memory leaks.
3. **Use (`57 / 57`):** Registered Blood classes pass live scene integration tests covering lifecycle virtuals, signals, hinted properties and groups, default arguments, `_notification`, `_to_string`, `RefCounted` virtual returns, Blood-extends-Blood inheritance, deferred self-destruction during `lend`, traps, and cross-thread guards.

### Platform support

| Platform | Status | Notes |
|---|---|---|
| **Linux (`x86-64`)** | Supported | Developed, benchmarked, and oracle-verified |
| **macOS (`arm64`)** | Experimental | Native demo and release export checks. Requires macOS 15 or later. |
| **Windows (`x86-64`)** | Experimental | Native demo and release export checks. Blood's Windows compiler is experimental. |
| **Android / iOS / Web** | Unsupported | No binding builds or tests |

<details>
<summary>Full conformance coverage breakdown (<code>conformance/</code>)</summary>

| Group | Total | Resolve | Call |
|---|---:|---:|---:|
| Utility functions | 114 | 114 | 103 |
| Builtin methods | 999 | 999 | 996 |
| Builtin constructors | 156 | 156 | 154 |
| Builtin destructors | 17 | 17 | n/a |
| Builtin operators | 749 | 749 | 724 |
| Builtin members | 62 | n/a | 62 |
| Builtin constants | 210 | n/a | 210 |
| Index and key reads | 24 | n/a | 24 |
| Builtin enum values | 24 | n/a | 24 |
| Calls with every optional argument omitted | 126 | n/a | 126 |
| Engine class methods (1,036 classes) | 16,822 | 15,385 | 11,782 |
| Engine class properties | 4,162 | n/a | 4,033 |
| Instantiable classes created | 912 | n/a | 808 |
| Singletons read | 41 | n/a | 19 |

- Of the 16,822 engine class methods, 15,385 are resolvable; the remaining 1,437 are virtual callbacks (1,380 exposed as typed, hash-checked `godot.<Class>.on_<virtual>` helpers across 105 classes).
- **Builtin & utility suite:** `6,955` calls recorded with no errors (`6,914` compared exact + `41` smoke-tested), zero memory leaks on repeated execution. Non-exact cases are documented in [`conformance/exclusions.tsv`](conformance/exclusions.tsv).
- **Engine class suite:** `22,301` repeatable, `bwrap`-sandboxed calls match Godot (`19,977` value-compared + `2,324` error-free), including `3,857 / 4,083` settable properties set to a non-default sample value and read back changed, plus `39 / 41` singletons verified (the other 2 exist only inside the editor). Skipped cases are itemized in [`conformance/class_exclusions.tsv`](conformance/class_exclusions.tsv).
- **Out of scope:** GDScript language built-ins (`preload`, `range`, `len`, `assert`, etc. in `@GDScript`) are not exposed by GDExtension.

</details>

<details>
<summary>Known limitations</summary>

- **Godot 4.7.2 editor import bug:** Godot 4.7.2 aborts on first editor import when an extension registers classes (`godot#111645`, fixed upstream in PR #126531). The C glue works around this by unregistering classes just before the faulty step in editor mode; one edge case remains when an editor plugin holds a Blood object on editor exit.
- **Freed manual handles:** Manually managed handles (`Node`, `Object`, etc.) do not check liveness on every call. Using a freed handle — including passing it to `godot.is_instance_valid` — can crash the game. Store `get_instance_id()` and check `godot.is_instance_id_valid(id)` or re-acquire with `Object.from_instance_id(id)`.
- **Traps:** After a Blood trap inside a callback, that object becomes unusable and live Godot values in the trapped frame leak; other objects continue working.
- **Threads:** A Blood instance may only be used on the thread that created it.
- **Windows DLL lifetime:** Blood registers cleanup callbacks for the lifetime of the process.
  The binding keeps the DLL loaded until the process exits. Close the editor before replacing the DLL.
- **Mac exports:** The official universal Godot template includes an Intel executable.
  The demo library supports Apple Silicon only. Godot warns about the missing Intel library during export.
- **Editor execution:** Blood classes register as runtime classes (no `#[class(tool)]` mode yet).
- **Virtual callbacks:** Prefer generated `godot.<Class>.on_<virtual>` helpers over raw `class.virtual0..10`, which are not hash-checked.
- **Not built yet:** Bitfield flag registration, dynamic `_get`/`_set`/`_get_property_list` property hooks, typed signal emitters, and hot reload.
- **Undocumented getters:** 27 Godot properties have a getter omitted from Godot's API dump; read them with `object.get("name")`.

</details>

## Getting started

Start with the **[API Docs]** and **[Concepts & Guide]** (or **[Coming from gdext]** if you already know Rust's `gdext`), then inspect the working scene in [`demo/`](demo/).

**Requirements:** Blood 0.0.23, Clang 16+, Godot 4.7.2, Python 3.11+ (stdlib only), and Bubblewrap (`bwrap`) for the sandboxed conformance suite. Cargo is optional (only needed to run the Rust reference in `bench/`).

```sh
GODOT=/path/to/godot demo/run.sh
```

With `blood` and `godot` on `PATH`, run `python demo/run.py` on any of the three
desktop targets. On Windows, use the x64 Native Tools prompt with LLVM, `lld-link`
and the Windows SDK installed. Set `GODOT` to the Godot console executable if
`godot` is not on `PATH`. On macOS, use the executable inside the app bundle.

Install the matching Godot export templates and add `--export` to test the
release build. This runs the exported game outside the source tree and checks
that a native scene node receives callbacks and a Blood method returns Unicode
text. These demo checks do not run the Linux sandboxed conformance suites.

<details>
<summary>All build, benchmark, and conformance commands</summary>

Run from the repository root. Pass `GODOT=/path/to/godot` if your Godot 4.7.2 binary is not at `$HOME/.local/opt/godot/Godot_v4.7.2-stable_linux.x86_64`.

| Command | Does |
|---|---|
| `demo/run.sh` | Builds the demo library and runs 4 checks in Godot: GDScript calls, a Blood class in a 30-frame scene (`57 / 57` checks), a trap inside a method, and cross-thread safety |
| `python3 -B gen/docs.py` | Generates the offline API documentation site in `docs/` (open `docs/index.html`) and verifies all internal links and anchors |
| `python3 -B gen/api.py` | Loads `api/4.7.2/extension_api.json` and verifies all API counts |
| `demo/call_cost/run.sh 200 keys` | Measures GDScript &rarr; Blood call overhead with 200 registered classes |
| `bench/run.sh` | Builds and runs GDScript, Rust (`gdext`), and Blood benchmarks, verifies checksums, writes `bench/results.json` |
| `conformance/runner/run.sh` | Rebuilds and runs the 6,955-call builtin/utility conformance suite and leak check |
| `conformance/class_runner/run.sh` | Builds (~1.43 GB peak RAM) and runs the 22,301-call sandboxed engine class conformance suite |
| `conformance/run_oracle.sh` | Regenerates builtin/utility oracle cases and records `conformance/expected.tsv` |
| `conformance/run_class_oracle.sh` | Regenerates engine class oracle baseline in `conformance/class_expected.tsv` (~4 min, `bwrap` sandboxed) |
| `python3 -B conformance/compare.py conformance/actual.tsv --resolved conformance/resolved.tsv --class-actual conformance/class_actual.tsv` | Prints the combined coverage table |

</details>

<details>
<summary>Repository layout</summary>

| Folder | Holds |
|---|---|
| `api/4.7.2/` | Godot 4.7.2 dumps: `extension_api.json` (with docs) and `gdextension_interface.h` |
| `gen/` | Stdlib-only Python generators for Blood bindings, C glue, conformance runners, and HTML docs (`gen/docs.py`) |
| `godot/` | The `godot` Blood package: runtime library, builtins, globals, `Object`, and C glue |
| `classes/` | The `godot_classes` Blood package: all 1,035 generated engine classes |
| `demo/` | Working Blood extension library and Godot scene test suite |
| `conformance/` | GDScript oracle, test cases, Blood runners, exclusions, and coverage report |
| `bench/` | GDScript, Rust (`gdext`), and Blood benchmark workloads and harness |
| `docs/` | Generated offline HTML API reference (gitignored; built via `python3 -B gen/docs.py` and deployed to GitHub Pages) |
| `misc/assets/` | Visual assets used by this README |
| `workspace.blood` | Blood workspace joining `godot` and `demo` |

</details>

## License

`godot-blood` is licensed under the **[MIT License](LICENSE)** — permissive for both open-source and commercial games, with no copyleft restrictions.

`api/4.7.2/gdextension_interface.h`, `godot/glue/gdextension_interface.h`, `api/4.7.2/extension_api.json`, and the generated API descriptions in `docs/` derive from Godot Engine (MIT License); see [`THIRD_PARTY_LICENSES.md`](THIRD_PARTY_LICENSES.md) for full notices. `godot-blood` is not affiliated with or endorsed by the Godot Foundation.

## Contributing

Contributions and bug reports are welcome. Keep these repository rules in mind:

- **No comments in code:** Applies to Blood, C, Python, GDScript, shell, YAML, CSS, JS, and generated files.
- **Documentation:** Hand-written project docs live in `README.md` and [`ARCHITECTURE.md`](ARCHITECTURE.md); API docs in `docs/` are generated by `gen/docs.py`.
- **Never hand-edit generated files:** Update the generator in `gen/` and re-run it.
- **Pinned toolchain:** Keep Blood 0.0.23 and the Godot 4.7.2 dump pinned until an explicit upgrade.

[API Docs]: https://ray.computer/godot-blood/
[Concepts & Guide]: https://ray.computer/godot-blood/concepts.html
[Coming from gdext]: https://ray.computer/godot-blood/concepts.html#coming-from-gdext
[Architecture]: ARCHITECTURE.md
[Godot]: https://godotengine.org
[Blood]: https://github.com/anomalyco/blood
[gdext]: https://github.com/godot-rust/gdext
