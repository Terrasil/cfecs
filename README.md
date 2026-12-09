## ECS

ECS is a general-purpose header-only C++26 Entity Component System library focused on fast single-threaded execution, cache efficiency and low memory overhead. It has no external dependencies and does not require RTTI. A non-templated World with dynamic registration of C++ types and dynamic archetype signatures. Entity handles use a 32-bit index and generation; exhausted generations are retired. Type and table IDs are 32-bit. No 32/64-component mask limit. Handles are scoped to their world; component IDs are process-local, not serialization IDs. Dynamic-library boundaries are unverified.

### Basic Usage

Add the `include` directory to the compiler's include paths and enable C++26 mode.

```cpp
#include <te/ecs/ECS.hpp>
#include <string>
struct Position { float x{}, y{}; };
struct Velocity { float x{}, y{}; };
struct Health { int value{100}; };
int main() {
  using namespace te::ecs;
  World world;
  world.register_component<Health>(Storage::Sidecar);
  auto e = world.create(Position{1,2}, Velocity{3,4});
  world.emplace<std::string>(e, "player");
  world.emplace<Health>(e, 100);
  auto sys = world.system<Position, const Velocity>([](Position& p, const Velocity& v) {
    p.x += v.x; p.y += v.y;
  });
  world.update();
  world.remove<Health>(e);
  world.remove_system(sys);
  world.destroy(e);
}
```

### Storage Policies

- Automatic: Dense for nonthrowing move construction and move assignment (except bool); otherwise Stable.
- Dense: separate typed SoA columns, dynamic signatures, lazy table creation, cached transition edges including the inserted/removed column index, direct column lookup for the first 16 IDs (binary-search fallback for every other ID). Dense queries use typed pointer loops without per-entity type lookup.
- Sidecar: any number of explicitly registered trivial, nonthrowing-default-constructible, trivially copy-assignable types. Table-aligned columns allocated on first use, presence masks; add/remove does not migrate entities. Fully present columns use a dense loop; partial columns use bitset intersections and contiguous runs. An absent value still occupies a slot once a column exists. Sidecars migrate when the dense archetype changes.
- Sparse: paged sparse index and packed values; single-type queries scan packed values. Multi-component queries may drive iteration from the smallest required sparse pool when it has at most one quarter of matching table rows; otherwise they scan matching tables. The threshold is a simple heuristic; iteration order is unspecified. Types that cannot be safely relocated use Stable instead.
- Stable: sparse index with individually allocated objects; references remain valid until component removal, entity destruction, or world destruction.

Register explicit policies before first use of the type in that world. Policies are fixed after registration. No automatic workload profiling or layout conversion yet. Types must be non-array, cv-unqualified object types with nonthrowing destructors. Move-only, immovable, over-aligned and non-default-constructible types are supported via emplace with the appropriate policy. C++ type definitions must be known to the compiled program.

### API and Semantics

`create()`, `create(values...)`, `create_default<T...>()`, `bulk_create<T...>(span<Entity>)`, `destroy`, `bulk_destroy`; `emplace<T>` rejects duplicates, `add<T>` is idempotent and default constructs if absent, `get_or_emplace<T>`, `get<T>`, `try_get<T>`, `has<T>`, `remove<T>`, `valid`. `query<T...>()` returns a reusable query; `each`, `each_entity`, `each_optional<...>`, `each_excluding<...>`, `chunks` (dense-only). `World::each` caches queries by type pack. Read-only components can be requested as `const T`. `fused_each<T...>(f,g,...)` is explicit entity-local fusion, only safe if the changed execution order is semantically valid.

`add_system(f)` registers a callback receiving World; `system<T...>(f)` registers a cached typed query. `enable(id,bool)`, `remove_system`, `update()` execute enabled systems in registration order. This is a sequential scheduler, not a dependency-graph scheduler. `defer(f)` / `flush()` allow deferred structural operations. Structural changes during queries are rejected to prevent pointer invalidation. Dense/Sparse/Sidecar references may be invalidated by structural changes. Deferred exceptions and malformed bulk-destroy input are not transactional; bulk destroy requires unique valid handles. No concurrent mutation support. `bytes()` estimates principal structures and column capacities, excluding map allocations, query allocations, component-owned allocations and allocator overhead.

### Validation

Validated with GCC 14.2, `-std=c++2c`, on Linux; not GCC 16.2, MSVC or MinGW yet. Uses concepts, constraints, templates, fold expressions, type checks, std::span, bit operations and std::move_only_function. C++26 build mode does not imply full C++26 feature support. Previous development tests include 100,000 randomized operations, 10,000 systems, RAII, multiple sidecars and 72 types simultaneously across translation units. Core tests include copy-only creation. This release has not undergone a fresh sanitizer run. Tests are not proof of absence of bugs.

### Limitations

No adaptive reorganization, owning groups, zero-storage tags, explicit relations/events, dependency scheduler or external thread pool integration. Empty tag-like structs are ordinary components. TE ECS is a generic experimental core, not a feature-complete drop-in EnTT replacement. Some structural operations and individual random access remain slower than competing libraries. Performance varies with workload.

### Query and Memory Management Details

- `get<A,B,...>(entity)` returns a tuple of references, `try_get<A,B,...>` a tuple of pointers (all null for an invalid handle). The const World overload returns const references/pointers. Types must be distinct.
- Dense `each_excluding` skips entire tables, and dense `each_optional` resolves optional columns once per table. Sidecar/sparse optionals or exclusions use the generic fallback.
- `reserve(n)` reserves entity record capacity and the empty table; `reserve<T...>(n)` reserves the physical dense table corresponding to the type pack, including any existing sidecar columns. It does not preallocate independent sparse pools. Use both calls as appropriate.
- `compact()` requests standard `shrink_to_fit()` for vectors, including sparse pool vectors, and releases wholly empty sparse pages. It preserves entity handles, not the addresses of non-stable components. Shrinking is non-binding under the C++ standard. It does not discard tables or query caches.
- `clear()` removes all live entities, destroys components and retains capacities and registered systems. All former live handles are invalidated. Pending deferred callbacks are not discarded; flush/manage them before clearing.
- GNU/Clang always-inline annotation is limited to the hot lookup functions, with a portable inline fallback. No custom allocator.

