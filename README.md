# CFECS

CFECS (Cache-Friendly Entity Component System) is a general-purpose header-only C++26 Entity Component System library focused on cache efficiency, low memory overhead and fast single-threaded execution.

The implementation uses typed structure-of-arrays columns, dynamic archetypes, constrained templates, cached queries and specialized storage policies. It uses standard C++ containers and the standard allocator, with no external dependencies and no required RTTI.

### Features

* Dynamic registration of C++ component types, with no fixed 32- or 64-type mask limit
* Dynamic archetypes and cached structural transitions
* Dense, Sidecar, Sparse, Stable and Tag storage policies
* RAII, move-only, non-default-constructible, immovable and over-aligned components through appropriate storage policies
* Entity creation, destruction and generational handle validation
* Component insertion, removal, replacement, patching and multi-component access
* Single-migration insertion and removal of multiple components
* Bulk entity and component operations, with a whole-archetype fast path for compatible dense tables
* Required, excluded and optional component queries, including combined filters
* Cached typed queries, read-only queries, entity iteration, query counts and dense chunk access
* Sequential systems, explicit execution order, entity-local fusion and deferred commands
* Memory reservation, compaction and release of empty Sidecar columns and Sparse pages
* No external dependencies

### Basic Usage

Add the `include` directory to the compiler's include paths.

```cpp
#include <cfecs/cfecs.hpp>

struct Position { float x{}, y{}; };
struct Velocity { float x{}, y{}; };
struct Health { int value{100}; };
struct Dead {};

int main() {
    cfecs::World world;
    world.register_component<Dead>(cfecs::Storage::Tag);

    auto entity = world.create(Position{1, 2}, Velocity{3, 4});
    world.emplace<Health>(entity, 100);

    world.query<Position, const Velocity>()
        .each_excluding<Dead>([](Position& p, const Velocity& v) {
            p.x += v.x;
            p.y += v.y;
        });

    world.patch<Health>(entity, [](Health& hp) { hp.value -= 10; });
    world.destroy(entity);
}
```

### Components and Entities

```cpp
auto e = world.create(Position{});
world.emplace_many(e, Velocity{1, 2}, Health{100});

auto [position, velocity] = world.get<Position, Velocity>(e);
world.emplace_or_replace<Health>(e, 80);

if (world.all_of<Position, Velocity>(e)) {
    world.remove<Velocity, Health>(e);
}

world.clear_components(e); // Retain the entity, remove its components.
world.destroy(e);
```

`emplace<T>` rejects duplicates. `add<T>` is idempotent and default constructs if absent. `get<T>` rejects invalid entities or absent components; `try_get<T>` returns null. `get_unchecked<T>` requires a valid local entity with an existing component. `replace` and `emplace_or_replace` require assignable component types. `clone<T...>` copies the selected copy-constructible components, not every component automatically. `emplace_many` stages values, inserts new external components, and migrates dense columns once. `remove<T,U,...>` returns the number of removed components. Use `all_of`, `any_of` and `none_of` for presence checks.

Entity handles use a 32-bit index and generation; exhausted generations are retired. Type and table IDs are 32-bit. IDs are local to the world (entity handles) or process (component IDs), not persistent serialization identifiers. An entity from another world can have the same numeric handle; do not mix handles across worlds. Shared-library boundaries remain unverified.

### Storage Policies

* `Automatic`: Dense for types with nonthrowing move construction and assignment, otherwise Stable.
* `Dense`: typed SoA columns; optimal for stable component sets and continuous iteration. Structural changes migrate data between archetypes.
* `Sidecar`: table-aligned columns with presence bitmaps, suitable for frequently changing trivial components. Values are allocated lazily for the whole table; a value slot exists for each row while its column exists. Multiple Sidecars are supported.
* `Sparse`: packed values and paged indices, suitable for rare components and rapid independent changes. Unsafe-to-relocate types use Stable.
* `Stable`: individually allocated objects behind a sparse index; addresses remain stable until removal, destruction or world destruction.
* `Tag`: explicitly registered trivial empty types with presence-only sparse storage and a shared empty token. No per-entity object value is allocated, but membership indices consume memory. References to Tag values do not identify individual entities and must be treated as stateless tokens. Dense storage can be more memory-efficient for common tags; Tag is not automatically selected.

Register an explicit policy before first use of a type in that world. Policies are fixed after registration. Types must be cv-unqualified, non-array objects with nonthrowing destructors. Sidecar requires trivial copyability and nonthrowing default construction/assignment. The library does not automatically change layouts based on workload.

### Bulk Operations

```cpp
std::vector<cfecs::Entity> entities(100000);
world.bulk_create<Position>(entities);
world.bulk_add<Velocity, Health>(entities);
world.bulk_remove<Velocity, Health>(entities);
world.bulk_destroy(entities);
```

When a batch covers a complete dense table in its current row order, both tables have no Sidecar columns, and the requested types satisfy the operation's requirements, bulk component changes transfer columns as a whole. Otherwise the generic path operates on individual entities. The API checks invalid handles and duplicates before batch mutation. A constructor failure in the generic bulk-add path can leave earlier entities modified; batches are not general transactions. Single-entity multi-add rolls back newly inserted external components on construction/allocation failure. The whole-table path stages new columns before moving existing data.

### Queries and Systems

```cpp
auto query = world.query<Position, const Velocity>();
query.each([](Position& p, const Velocity& v) { p.x += v.x; });
query.each_filtered(cfecs::Types<Dead>{}, cfecs::Types<const Health>{},
    [](Position& p, const Velocity& v, const Health* hp) {
        if (hp && hp->value > 0) p.y += v.y;
    });

const auto& read_only = world;
read_only.query<Position>().each([](const Position& p) { (void)p; });

const auto system = world.system<Position, const Velocity>(
    [](Position& p, const Velocity& v) { p.x += v.x; });
world.set_system_order(system, -10);
world.update();
```

`Query::count`, `each_entity`, `each_optional`, `each_excluding`, `each_filtered` and `chunks` are available. Chunks require Dense components. Dense queries resolve columns per table; Sparse queries can iterate a small required pool. `World::each<T...>` caches a query. `fused_each` is explicit entity-local fusion and must preserve system semantics. `World::each_entity` iterates all live handles, including empty entities.

Systems run sequentially in registration order by default. `set_system_order` selects an ascending integer priority, with registration order breaking ties. `enable(id, bool)`, `remove_system`, `add_system` and `update` control systems; IDs are not reused. System mutation during update is rejected.

### Safety and Memory

Structural changes during query callbacks are rejected; use `defer` followed by `flush` (also performed by `update`). A failing deferred command is consumed, already executed effects are not rolled back, and subsequent commands remain queued in order. Commands appended during a flush execute in a later flush. Recursive flush/update is rejected. User component constructors/destructors must not re-enter the ECS while it is modifying storage. Callback exceptions can leave component values partially modified.

References, pointers and spans to Dense, Sparse and Sidecar data can be invalidated by structural changes, reservation and compaction. Query objects remain valid only while their World is alive. Stable component addresses are preserved until removal. No concurrent mutation or automatic parallel scheduling is provided; external synchronization is required.

`reserve(n)` reserves entity records and the empty table. `reserve<T...>(n)` reserves a matching physical dense table. `compact()` requests standard vector shrinking, releases empty Sparse index pages and drops empty Sidecar columns, invalidating affected query caches. It preserves live handles but not non-stable addresses. Empty archetypes are retained to preserve cached pointers. `clear()` removes all entities while retaining registered types, systems and reusable storage. It does not discard deferred commands. `bytes()` estimates principal container capacities; it excludes some map/query allocations, component-owned allocations and allocator overhead.

### Intended Use

* Game engines and real-time simulations
* Data-oriented gameplay systems
* CPU-side rendering preparation
* Large mixed-component worlds
* Single-threaded processing and externally scheduled work

### Status and Limitations

The implementation uses optimized bulk initialization, whole-table transfer and Sidecar bitmap iteration while retaining standard containers and the existing architecture. It remains experimental, not a feature-complete drop-in replacement for EnTT or Flecs. No integrated lifecycle event/observer facility, component enable/disable state, built-in relationships, owning groups or dependency scheduler is provided. System IDs are not recycled. Whole-table migration applies only to compatible complete batches; mixed/subset batches use the generic path. Cross-world handle checking is not automatic. Tests do not establish absence of defects or maximum performance on other platforms.

The target standard is C++26. The verified GCC build uses GCC 14.2 in `-std=c++2c` mode (partial C++26 implementation), with constrained templates, concepts, fold expressions and typed specialization. Full C++26 conformance, GCC 16.2, MSVC and MinGW/Windows require further validation. No custom allocator or explicit SIMD intrinsics are required.

### Compiler Optimization

Dense queries use typed contiguous component columns. Callback types and component packs are resolved at compile time, so simple callbacks can be inlined and auto-vectorized. The compiler may emit runtime alias checks when needed. Use `const` for read-only component arguments, `each` rather than `each_entity` when entity handles are not needed, and `chunks` for explicit contiguous-span processing. No architecture-specific intrinsics, alignment promises, aliasing promises or permissive floating-point pragmas are imposed by the library.

For the development baseline, use `-std=c++2c -O3 -march=native` with GCC (or equivalent options for the actual deployment target). Add `-flto=auto` if link-time optimization is appropriate. `-ftree-reassoc`, loop vectorization and SLP vectorization are enabled at `-O3` in the tested GCC 14.2 build. For a compiler report, use `-fopt-info-vec-optimized -fopt-info-vec-missed`. Reassociation of floating-point expressions that changes rounding is not enabled by the library. Permissive FP flags must be chosen by the system author only when their numerical semantics allow it.

Sidecar iteration uses standard unsigned bit arithmetic to clear the lowest contiguous run in a Sidecar presence bitmap without rebuilding its mask from two dependent shift counts. On x86-64 with BMI support, the compiler can select a lowest-set-bit instruction automatically. Bulk creation initializes compatible columns in one vector resize; nontrivial or potentially throwing construction retains the per-object path. Whole-table transfers use range insertion for eligible trivial copy/move types. The complete-table batch path compares full generational handles in current table order and falls back to general validation for other batches.

Instruction-cost reference: [uops.info](https://uops.info/table.html). Instruction latency and throughput are processor-specific; benchmark with the target workload and CPU. Static instruction costs alone do not predict whole-ECS performance. C++26 reflection is not required by the implementation.
