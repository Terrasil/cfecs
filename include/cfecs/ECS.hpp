#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <limits>
#include <memory>
#include <span>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

#if defined(__GNUC__) || defined(__clang__)
#define CFECS_INLINE [[gnu::always_inline]] inline
#else
#define CFECS_INLINE inline
#endif
namespace cfecs {
using Entity=std::uint64_t;
using ComponentId=std::uint32_t;
using SystemId=std::size_t;
inline constexpr std::uint32_t nil=UINT32_MAX;
enum class Storage { Automatic, Dense, Sparse, Stable, Sidecar, Tag };
template<class T> inline constexpr bool tag_safe=std::is_empty_v<T> && std::is_trivially_default_constructible_v<T> && std::is_trivially_copyable_v<T>;
template<class T> concept Component=std::is_object_v<T> && !std::is_array_v<T> && std::same_as<T,std::remove_cvref_t<T>> && std::is_nothrow_destructible_v<T>;
template<class T> using Base=std::remove_cvref_t<T>;
template<class T> inline constexpr bool dense_safe=std::is_nothrow_move_constructible_v<T> && std::is_nothrow_move_assignable_v<T> && !std::same_as<T,bool>;
template<class T> inline constexpr bool sidecar_safe=dense_safe<T> && std::is_trivially_copyable_v<T> && std::is_nothrow_default_constructible_v<T> && std::is_trivially_copy_assignable_v<T>;
template<class... T> struct Types{};
template<class... T> struct QueryKey{};
template<class... T> struct AddKey{};
template<class... T> struct RemoveKey{};
template<class T,class... U> inline constexpr unsigned occurrences=(0u+...+unsigned(std::same_as<Base<T>,Base<U>>));
template<class... T> inline constexpr bool unique_types=((occurrences<T,T...> == 1)&&...);
namespace detail {
inline std::atomic<std::uint64_t> next_type{0},next_pack{0};
template<class T> ComponentId id(){static const auto v=[](){auto n=next_type.fetch_add(1,std::memory_order_relaxed);if(n>=nil)throw std::length_error("component IDs exhausted");return ComponentId(n);}();return v;}
template<class T> std::size_t pack_id(){static const auto v=next_pack.fetch_add(1,std::memory_order_relaxed);return v;}
template<class V> void reserve_more(V& v,std::size_t n){if(v.capacity()<n){auto c=v.capacity();v.reserve(std::max(n,c+c/2+8));}}
struct ColumnBase {
 virtual ~ColumnBase()=default;
 virtual void reserve(std::size_t)=0;
 virtual void append_move(ColumnBase&,std::size_t) noexcept=0;
 virtual void append_all(ColumnBase&) noexcept=0;
 virtual void erase(std::size_t) noexcept=0;
 virtual void pop() noexcept=0;
 virtual void clear() noexcept=0;
 virtual void compact()=0;
 virtual std::size_t bytes() const noexcept=0;
};
template<class T> struct Column final:ColumnBase {
 // bool and immovable types cannot be registered as Dense.
 using Value=std::conditional_t<dense_safe<T>,T,std::unique_ptr<T>>;
 std::vector<Value> values;
 void reserve(std::size_t n) override {reserve_more(values,n);}
 void append_move(ColumnBase& s,std::size_t r) noexcept override {values.emplace_back(std::move(static_cast<Column&>(s).values[r]));}
 void append_all(ColumnBase& s) noexcept override {
  auto& src=static_cast<Column&>(s).values;
  if constexpr(std::is_trivially_copyable_v<Value> && std::is_trivially_copy_constructible_v<Value> && std::is_trivially_copy_assignable_v<Value> && std::is_trivially_move_constructible_v<Value>) {
   values.insert(values.end(),src.cbegin(),src.cend());
  } else {
   for(auto& x:src)values.emplace_back(std::move(x));
  }
 }
 void erase(std::size_t r) noexcept override {if(r+1!=values.size())values[r]=std::move(values.back());values.pop_back();}
 void pop() noexcept override {values.pop_back();}
 void clear() noexcept override {values.clear();}
 void compact() override {values.shrink_to_fit();}
 std::size_t bytes() const noexcept override {return sizeof(*this)+values.capacity()*sizeof(Value);}
 T* data() noexcept {if constexpr(dense_safe<T>)return values.data();else return nullptr;}
 // Keep the throwing/nontrivial constructor path and its existing rollback order.
 void append_default(std::size_t n,std::size_t& done) requires std::default_initializable<T> {
  if constexpr(dense_safe<T> && std::is_trivially_copyable_v<T> && std::is_nothrow_default_constructible_v<T>){
   values.resize(values.size()+n);done=n;
  }else for(std::size_t j=0;j<n;++j){emplace();++done;}
 }
 template<class... A> T& emplace(A&&...a){if constexpr(dense_safe<T>)return values.emplace_back(std::forward<A>(a)...);else return *values.emplace_back(std::make_unique<T>(std::forward<A>(a)...));}
};
struct SidecarBase {
 virtual ~SidecarBase()=default;
 virtual void reserve(std::size_t)=0;
 virtual void append(SidecarBase*,std::size_t) noexcept=0;
 virtual void erase(std::size_t) noexcept=0;
 virtual void clear() noexcept=0;
 virtual void compact()=0;
 virtual std::size_t bytes() const noexcept=0;
 std::vector<std::uint64_t> bits;
 std::size_t count=0;
 bool has(std::size_t r)const noexcept{return (bits[r/64]>>(r%64))&1;}
 void set(std::size_t r,bool v) noexcept {auto& b=bits[r/64];auto k=std::uint64_t(1)<<(r%64);bool old=(b&k)!=0;if(old==v)return;b^=k;if(v)++count;else --count;}
};
template<class T> struct Sidecar final:SidecarBase {
 using Value=std::conditional_t<sidecar_safe<T>,T,std::byte>;
 std::vector<Value> values;
 explicit Sidecar(std::size_t n){values.resize(n);bits.resize((n+63)/64);}
 void reserve(std::size_t n) override {reserve_more(values,n);reserve_more(bits,(n+63)/64);}
 void append(SidecarBase* src,std::size_t row) noexcept override {auto r=values.size();values.emplace_back();if(r%64==0)bits.push_back(0);if(src&&src->has(row)){values[r]=static_cast<Sidecar*>(src)->values[row];set(r,true);}}
 void erase(std::size_t r) noexcept override {auto last=values.size()-1;if(r!=last){values[r]=values[last];set(r,has(last));}set(last,false);values.pop_back();if(last%64==0)bits.pop_back();}
 void clear() noexcept override {values.clear();bits.clear();count=0;}
 void compact() override {values.shrink_to_fit();bits.shrink_to_fit();}
 std::size_t bytes()const noexcept override{return sizeof(*this)+values.capacity()*sizeof(Value)+bits.capacity()*8;}
 T* data()noexcept{if constexpr(sidecar_safe<T>)return values.data();else return nullptr;}
};
struct SparseBase {
 virtual ~SparseBase()=default;
 virtual bool has(std::uint32_t) const noexcept=0;
 virtual void erase(std::uint32_t) noexcept=0;
 virtual std::size_t bytes() const noexcept=0;
 virtual std::span<const std::uint32_t> entities() const noexcept=0;
 virtual void clear() noexcept=0;
 virtual void compact()=0;
};
template<class T,bool Stable> struct Sparse final:SparseBase {
 static constexpr std::size_t page_size=1024;
 using Page=std::array<std::uint32_t,page_size>;
 using Value=std::conditional_t<Stable||!dense_safe<T>,std::unique_ptr<T>,T>;
 std::vector<std::unique_ptr<Page>> pages;
 std::vector<std::uint32_t> ids;
 std::vector<Value> values;
 bool tag=false;
 explicit Sparse(bool is_tag=false):tag(is_tag){}
 static T& token() requires(tag_safe<T>){static T value{};return value;}
 std::uint32_t row(std::uint32_t i) const noexcept {auto p=i/page_size;return p<pages.size()&&pages[p]?(*pages[p])[i%page_size]:nil;}
 std::uint32_t& slot(std::uint32_t i) noexcept {return (*pages[i/page_size])[i%page_size];}
 bool has(std::uint32_t i) const noexcept override{return row(i)!=nil;}
 T* get(std::uint32_t i) noexcept {auto r=row(i);if(r==nil)return nullptr;if constexpr(tag_safe<T>){if(tag)return &token();}if constexpr(std::same_as<Value,T>)return &values[r];else return values[r].get();}
 template<class... A> T& emplace(std::uint32_t i,A&&...a){if(has(i))throw std::logic_error("component already present");auto p=i/page_size;if(p>=pages.size())pages.resize(p+1);if(!pages[p]){pages[p]=std::make_unique<Page>();pages[p]->fill(nil);}reserve_more(ids,ids.size()+1);if constexpr(tag_safe<T>){if(tag){[[maybe_unused]] T tmp(std::forward<A>(a)...);slot(i)=std::uint32_t(ids.size());ids.push_back(i);return token();}}reserve_more(values,values.size()+1);if constexpr(std::same_as<Value,T>)values.emplace_back(std::forward<A>(a)...);else values.emplace_back(std::make_unique<T>(std::forward<A>(a)...));slot(i)=std::uint32_t(ids.size());ids.push_back(i);return *get(i);}
 void erase(std::uint32_t i) noexcept override {auto r=row(i);if(r==nil)return;if constexpr(tag_safe<T>){if(tag){if(r+1!=ids.size()){auto last=ids.back();ids[r]=last;slot(last)=r;}slot(i)=nil;ids.pop_back();return;}}if(r+1!=ids.size()){auto last=ids.back();ids[r]=last;slot(last)=r;values[r]=std::move(values.back());}slot(i)=nil;ids.pop_back();values.pop_back();}
 std::size_t bytes() const noexcept override {std::size_t n=sizeof(*this)+pages.capacity()*sizeof(void*)+ids.capacity()*4+values.capacity()*sizeof(Value);for(auto& p:pages)if(p)n+=sizeof(Page);if constexpr(!std::same_as<Value,T>)n+=values.size()*sizeof(T);return n;}
 std::span<const std::uint32_t> entities() const noexcept override {return ids;}
 void clear() noexcept override {ids.clear();values.clear();for(auto& p:pages)if(p)p->fill(nil);}
 void compact() override {ids.shrink_to_fit();values.shrink_to_fit();for(auto& p:pages)if(p&&std::all_of(p->begin(),p->end(),[](auto v){return v==nil;}))p.reset();while(!pages.empty()&&!pages.back())pages.pop_back();pages.shrink_to_fit();}
};
struct SignatureHash {std::size_t operator()(const std::vector<ComponentId>& s)const noexcept {std::size_t h=s.size();for(auto x:s)h^=std::size_t(x)+0x9e3779b97f4a7c15ull+(h<<6)+(h>>2);return h;}};
}
class World {
public: using Entity=cfecs::Entity;
private:
 struct Meta {Storage storage;std::unique_ptr<detail::ColumnBase>(*make)();std::unique_ptr<detail::SparseBase> sparse;std::unique_ptr<detail::SidecarBase>(*make_side)(std::size_t);};
 struct Table;
 struct Transition {Table* dst{};std::size_t pivot{};};
 struct Table {
  std::uint32_t id{};std::vector<ComponentId> signature;std::vector<std::unique_ptr<detail::ColumnBase>> columns;std::vector<std::uint32_t> entities;
  std::unordered_map<ComponentId,Transition> add,remove;
  std::unordered_map<std::size_t,Table*> pack_add,pack_remove;
  std::array<detail::ColumnBase*,16> direct{};std::size_t capacity=0;
  std::unordered_map<ComponentId,std::unique_ptr<detail::SidecarBase>> sidecars;std::array<detail::SidecarBase*,16> direct_side{};
  detail::SidecarBase* side(ComponentId c)const noexcept{if(c<direct_side.size())return direct_side[c];auto it=sidecars.find(c);return it==sidecars.end()?nullptr:it->second.get();}
  ComponentId last_add=nil,last_remove=nil;Transition* last_add_dst=nullptr;Transition* last_remove_dst=nullptr;
  detail::ColumnBase* find(ComponentId c)const noexcept {if(c<direct.size())return direct[c];auto it=std::lower_bound(signature.begin(),signature.end(),c);return it!=signature.end()&&*it==c?columns[it-signature.begin()].get():nullptr;}
  void reserve(std::size_t n){if(n<=capacity)return;auto target=std::max(n,capacity+capacity/2+8);entities.reserve(target);for(auto& c:columns)c->reserve(target);for(auto& [id,c]:sidecars)c->reserve(target);capacity=target;}
 };
 struct Record {std::uint32_t row{},table{nil},generation{};};
 struct Plan {Table* table{};std::vector<detail::ColumnBase*> columns;bool all_dense=true;};
 std::vector<std::unique_ptr<Meta>> meta_;
 std::vector<detail::SparseBase*> sparse_;
 std::vector<std::unique_ptr<Table>> tables_;
 std::unordered_map<std::vector<ComponentId>,Table*,detail::SignatureHash> lookup_;
 std::vector<std::unique_ptr<Plan>> plans_;
 std::vector<std::shared_ptr<void>> queries_;
 std::vector<Record> records_;
 std::uint32_t free_=nil;std::size_t live_=0;mutable std::size_t iterations_=0;std::size_t side_epoch_=0;bool updating_=false,flushing_=false;
 struct System {std::move_only_function<void(World&)> fn;bool enabled=true;int order=0;};
 std::vector<SystemId> system_order_;bool order_dirty=false,custom_order=false;
 std::vector<System> systems_;
 std::vector<std::move_only_function<void(World&)>> deferred_;
 struct Guard {World& w;explicit Guard(World& x):w(x){++w.iterations_;}~Guard(){--w.iterations_;}};
 void structural()const {if(iterations_)throw std::logic_error("structural change during query; use defer()");}
 static std::uint32_t idx(Entity e)noexcept{return std::uint32_t(e);}
 Entity handle(std::uint32_t i)const noexcept{return (Entity(records_[i].generation)<<32)|i;}
 Record& checked(Entity e){if(!valid(e))throw std::out_of_range("invalid entity");return records_[idx(e)];}
 Table& table(const Record& r) noexcept{return *tables_[r.table];}
 Table* get_table(std::vector<ComponentId> sig){if(auto it=lookup_.find(sig);it!=lookup_.end())return it->second;if(tables_.size()>=nil)throw std::length_error("table IDs exhausted");auto t=std::make_unique<Table>();t->id=std::uint32_t(tables_.size());t->signature=std::move(sig);for(auto id:t->signature){t->columns.push_back(meta_[id]->make());if(id<t->direct.size())t->direct[id]=t->columns.back().get();}detail::reserve_more(tables_,tables_.size()+1);auto* ptr=t.get();lookup_.emplace(t->signature,ptr);tables_.push_back(std::move(t));return ptr;}
 Transition& transition(Table& t,ComponentId id,bool adding){
  auto& last=adding?t.last_add:t.last_remove;auto& cached=adding?t.last_add_dst:t.last_remove_dst;
  if(last==id)return *cached;
  auto& map=adding?t.add:t.remove;
  if(auto it=map.find(id);it!=map.end()){last=id;cached=&it->second;return *cached;}
  auto sig=t.signature;auto it=std::lower_bound(sig.begin(),sig.end(),id);Transition edge;edge.pivot=std::size_t(it-sig.begin());if(adding)sig.insert(it,id);else sig.erase(it);
  edge.dst=get_table(std::move(sig));
  auto pos=map.emplace(id,std::move(edge)).first;last=id;cached=&pos->second;return *cached;
 }
 template<bool Adding> static void migrate(Table& src,const Transition& edge,std::size_t row)noexcept{auto& a=src.columns;auto& b=edge.dst->columns;auto k=edge.pivot;for(std::size_t j=0;j<k;++j)b[j]->append_move(*a[j],row);if constexpr(Adding){for(std::size_t j=k;j<a.size();++j)b[j+1]->append_move(*a[j],row);}else{for(std::size_t j=k;j<b.size();++j)b[j]->append_move(*a[j+1],row);}}

 template<Component T> Meta& ensure(){auto id=detail::id<T>();if(id<meta_.size()&&meta_[id])return *meta_[id];register_component<T>();return *meta_[id];}
 template<Component T> Meta* existing() const {auto id=detail::id<T>();return id<meta_.size()?meta_[id].get():nullptr;}
 detail::SidecarBase& ensure_side(Table& t,ComponentId id){if(auto* p=t.side(id))return *p;auto p=meta_[id]->make_side(t.entities.size());p->reserve(t.capacity);auto* raw=p.get();t.sidecars.emplace(id,std::move(p));if(id<t.direct_side.size())t.direct_side[id]=raw;++side_epoch_;return *raw;}
 void append_sides(Table& t,Table* src=nullptr,std::size_t row=0)noexcept{for(auto& [id,c]:t.sidecars)c->append(src?src->side(id):nullptr,row);}
 void prepare_sides(Table& src,Table& dst,std::size_t row){for(auto& [id,c]:src.sidecars)if(c->has(row))ensure_side(dst,id);}
 template<Component T,class... A> T& side_emplace(Table& t,std::size_t row,A&&...a){if constexpr(sidecar_safe<T>){auto& c=static_cast<detail::Sidecar<T>&>(ensure_side(t,detail::id<T>()));if(c.has(row))throw std::logic_error("component already present");T tmp(std::forward<A>(a)...);c.values[row]=tmp;c.set(row,true);return c.values[row];}else throw std::logic_error("invalid sidecar type");}
 template<Component T,class... A> T& non_dense_emplace(Meta& m,Entity e,A&&...a){if(m.storage==Storage::Sidecar){auto& r=records_[idx(e)];return side_emplace<T>(table(r),r.row,std::forward<A>(a)...);}return sparse_emplace<T>(m,idx(e),std::forward<A>(a)...);}
 std::uint32_t allocate(){if(free_!=nil){auto i=free_;free_=records_[i].row;return i;}if(records_.size()>=nil)throw std::length_error("entity IDs exhausted");auto i=std::uint32_t(records_.size());records_.push_back({});return i;}
 void rollback_id(std::uint32_t i)noexcept{records_[i].row=free_;records_[i].table=nil;free_=i;}
 void retire(std::uint32_t i)noexcept{auto& r=records_[i];r.table=nil;--live_;if(r.generation==UINT32_MAX)return;++r.generation;r.row=free_;free_=i;}
 void erase_row(Table& t,std::uint32_t row)noexcept{auto last=t.entities.back();if(row+1!=t.entities.size()){t.entities[row]=last;records_[last].row=row;}for(auto& c:t.columns)c->erase(row);for(auto& [id,c]:t.sidecars)c->erase(row);t.entities.pop_back();}
 void finish_move(std::uint32_t i,Table& src,Table& dst,std::uint32_t row)noexcept {auto r=std::uint32_t(dst.entities.size());append_sides(dst,&src,row);dst.entities.push_back(i);erase_row(src,row);records_[i].row=r;records_[i].table=dst.id;}
 template<Component T> T* sparse_get(Meta& m,std::uint32_t i)noexcept {if(m.storage==Storage::Stable)return static_cast<detail::Sparse<T,true>&>(*m.sparse).get(i);return static_cast<detail::Sparse<T,false>&>(*m.sparse).get(i);}
 template<Component T,class... A> T& sparse_emplace(Meta& m,std::uint32_t i,A&&...a){if(m.storage==Storage::Stable)return static_cast<detail::Sparse<T,true>&>(*m.sparse).emplace(i,std::forward<A>(a)...);return static_cast<detail::Sparse<T,false>&>(*m.sparse).emplace(i,std::forward<A>(a)...);}
 template<Component... T> Plan& plan(){auto id=detail::pack_id<Types<T...>>();if(id<plans_.size()&&plans_[id])return *plans_[id];std::vector<ComponentId> sig;bool dense=true;([&]{auto& m=ensure<T>();if(m.storage==Storage::Dense)sig.push_back(detail::id<T>());else dense=false;}(),...);std::sort(sig.begin(),sig.end());auto p=std::make_unique<Plan>();p->table=get_table(std::move(sig));p->columns={p->table->find(detail::id<T>())...};p->all_dense=dense;if(plans_.size()<=id)plans_.resize(id+1);plans_[id]=std::move(p);return *plans_[id];}
 template<class... T,std::size_t... I> Entity create_impl(Plan& p,std::index_sequence<I...>,T&&... v){auto& t=*p.table;t.reserve(t.entities.size()+1);auto i=allocate();std::size_t done=0;try{([&]{if(auto* c=p.columns[I])static_cast<detail::Column<Base<T>>*>(c)->emplace(std::forward<T>(v));++done;}(),...);}catch(...){for(std::size_t j=0;j<done;++j)if(p.columns[j])p.columns[j]->pop();rollback_id(i);throw;}records_[i].row=std::uint32_t(t.entities.size());records_[i].table=t.id;append_sides(t);t.entities.push_back(i);++live_;auto e=handle(i);if(!p.all_dense){try{([&]{if(!p.columns[I])non_dense_emplace<Base<T>>(*meta_[detail::id<Base<T>>()],e,std::forward<T>(v));}(),...);}catch(...){destroy(e);throw;}}return e;}
public:
 World(){get_table({});}World(const World&)=delete;World& operator=(const World&)=delete;World(World&&)=delete;World& operator=(World&&)=delete;
 template<Component T> ComponentId register_component(Storage s=Storage::Automatic){structural();if(s==Storage::Sparse&&!dense_safe<T>)s=Storage::Stable;auto id=detail::id<T>();if(id<meta_.size()&&meta_[id]){if(s!=Storage::Automatic&&s!=meta_[id]->storage)throw std::logic_error("storage policy already fixed");return id;}if(s==Storage::Automatic)s=dense_safe<T>?Storage::Dense:Storage::Stable;if(s==Storage::Sidecar&&!sidecar_safe<T>)throw std::invalid_argument("sidecar requires trivial noexcept default construction and assignment");if(s==Storage::Tag&&!tag_safe<T>)throw std::invalid_argument("tag requires a trivial empty type");if(s==Storage::Dense&&!dense_safe<T>)throw std::invalid_argument("dense requires noexcept move construction and assignment");auto m=std::make_unique<Meta>();m->storage=s;m->make=[]()->std::unique_ptr<detail::ColumnBase>{return std::make_unique<detail::Column<T>>();};m->make_side=[](std::size_t n)->std::unique_ptr<detail::SidecarBase>{return std::make_unique<detail::Sidecar<T>>(n);};if(s==Storage::Sparse||s==Storage::Tag)m->sparse=std::make_unique<detail::Sparse<T,false>>(s==Storage::Tag);if(s==Storage::Stable)m->sparse=std::make_unique<detail::Sparse<T,true>>();if(meta_.size()<=id)meta_.resize(std::size_t(id)+1);if(m->sparse)sparse_.push_back(m->sparse.get());meta_[id]=std::move(m);return id;}
 bool valid(Entity e)const noexcept{auto i=idx(e);return i<records_.size()&&records_[i].table!=nil&&records_[i].generation==std::uint32_t(e>>32);}
 std::size_t size()const noexcept{return live_;}
 std::size_t archetypes()const noexcept{return tables_.size();}
 void reserve(std::size_t n){structural();if(n>nil)throw std::length_error("entity capacity");records_.reserve(n);tables_[0]->reserve(n);}
 template<Component... T> requires unique_types<T...> void reserve(std::size_t n){structural();if(n>nil)throw std::length_error("entity capacity");auto& p=plan<T...>();p.table->reserve(n);}
 void compact(){structural();if(updating_)throw std::logic_error("compact during update");records_.shrink_to_fit();system_order_.shrink_to_fit();systems_.shrink_to_fit();for(auto& t:tables_){t->capacity=t->entities.size();t->entities.shrink_to_fit();for(auto& c:t->columns)c->compact();for(auto it=t->sidecars.begin();it!=t->sidecars.end();){if(it->second->count==0){auto id=it->first;if(id<t->direct_side.size())t->direct_side[id]=nullptr;it=t->sidecars.erase(it);++side_epoch_;}else{it->second->compact();++it;}}}for(auto* p:sparse_)p->compact();}
 void clear(){structural();for(auto* p:sparse_)p->clear();for(auto& t:tables_){for(auto i:t->entities)retire(i);t->entities.clear();for(auto& c:t->columns)c->clear();for(auto& [id,c]:t->sidecars)c->clear();}}

 Entity create(){structural();auto& t=*tables_[0];t.reserve(t.entities.size()+1);auto i=allocate();records_[i].row=std::uint32_t(t.entities.size());records_[i].table=0;append_sides(t);t.entities.push_back(i);++live_;return handle(i);}
 template<class... T> requires(sizeof...(T)>0 && (Component<Base<T>>&&...) && unique_types<T...> && (std::constructible_from<Base<T>,T&&>&&...)) Entity create(T&&...v){structural();auto& p=plan<Base<T>...>();auto values=std::tuple<Base<T>...>(std::forward<T>(v)...);return std::apply([&](auto&... x){return create_impl(p,std::index_sequence_for<T...>{},std::move_if_noexcept(x)...);},values);}
 template<Component... T> requires((std::default_initializable<T>&&...)&&unique_types<T...>) Entity create_default(){if constexpr(sizeof...(T)==0)return create();else {structural();auto& p=plan<T...>();return default_impl<T...>(p,std::index_sequence_for<T...>{});}}
private:
 template<Component... T,std::size_t... I> Entity default_impl(Plan& p,std::index_sequence<I...>){auto& t=*p.table;t.reserve(t.entities.size()+1);auto i=allocate();std::size_t done=0;try{([&]{if(auto* c=p.columns[I])static_cast<detail::Column<T>*>(c)->emplace();++done;}(),...);}catch(...){for(std::size_t j=0;j<done;++j)if(p.columns[j])p.columns[j]->pop();rollback_id(i);throw;}records_[i].row=std::uint32_t(t.entities.size());records_[i].table=t.id;append_sides(t);t.entities.push_back(i);++live_;auto e=handle(i);if(!p.all_dense){try{([&]{if(!p.columns[I])non_dense_emplace<T>(*meta_[detail::id<T>()],e);}(),...);}catch(...){destroy(e);throw;}}return e;}
 template<Component... T,std::size_t... I> void bulk_dense(Plan& p,std::span<Entity> out,std::index_sequence<I...>){auto& t=*p.table;auto n=out.size();std::array<std::size_t,sizeof...(T)> counts{};try{([&]{auto& c=*static_cast<detail::Column<T>*>(p.columns[I]);c.append_default(n,counts[I]);}(),...);}catch(...){for(std::size_t i=0;i<counts.size();++i)while(counts[i]){p.columns[i]->pop();--counts[i];}throw;}auto first=records_.size(),row=t.entities.size();records_.resize(first+n);t.entities.resize(row+n);for(std::size_t j=0;j<n;++j){auto i=std::uint32_t(first+j);records_[i]={std::uint32_t(row+j),t.id,0};t.entities[row+j]=i;out[j]=i;}live_+=n;}
public:
 void destroy(Entity e){structural();auto r=checked(e);auto i=idx(e);for(auto* p:sparse_)p->erase(i);erase_row(table(r),r.row);retire(i);}
 template<Component T,class... A> requires std::constructible_from<T,A&&...> T& emplace(Entity e,A&&...a){structural();auto i=idx(e);auto r=checked(e);auto& m=ensure<T>();if(m.storage==Storage::Sidecar)return side_emplace<T>(table(r),r.row,std::forward<A>(a)...);if(m.sparse){if(m.storage==Storage::Sparse){if constexpr(dense_safe<T>){T tmp(std::forward<A>(a)...);return sparse_emplace<T>(m,i,std::move(tmp));}}return sparse_emplace<T>(m,i,std::forward<A>(a)...);}auto& src=table(r);auto id=detail::id<T>();if(src.find(id))throw std::logic_error("component already present");auto& edge=transition(src,id,true);auto& dst=*edge.dst;prepare_sides(src,dst,r.row);if constexpr(!dense_safe<T>)throw std::logic_error("invalid dense storage");else {T tmp(std::forward<A>(a)...);dst.reserve(dst.entities.size()+1);auto* c=static_cast<detail::Column<T>*>(dst.columns[edge.pivot].get());auto& result=c->emplace(std::move(tmp));migrate<true>(src,edge,r.row);finish_move(i,src,dst,r.row);return result;}}
 template<Component T,class... A> requires std::constructible_from<T,A&&...> T& get_or_emplace(Entity e,A&&...a){if(auto* p=try_get<T>(e))return *p;return emplace<T>(e,std::forward<A>(a)...);}
 template<Component T> requires std::default_initializable<T> T& add(Entity e){structural();auto r=checked(e);auto id=detail::id<T>();auto& t=table(r);if constexpr(sidecar_safe<T>){if(auto* c=static_cast<detail::Sidecar<T>*>(t.side(id))){if(!c->has(r.row)){c->values[r.row]=T{};c->set(r.row,true);}return c->values[r.row];}}if(auto* c=t.find(id))return static_cast<detail::Column<T>*>(c)->data()[r.row];if constexpr(dense_safe<T> && std::is_nothrow_default_constructible_v<T>){if(id<meta_.size()&&meta_[id]&&meta_[id]->storage==Storage::Dense){auto& edge=transition(t,id,true);auto& dst=*edge.dst;prepare_sides(t,dst,r.row);dst.reserve(dst.entities.size()+1);auto& value=static_cast<detail::Column<T>*>(dst.columns[edge.pivot].get())->emplace();migrate<true>(t,edge,r.row);finish_move(idx(e),t,dst,r.row);return value;}}if(auto* p=get_at<T>(r,t,idx(e)))return *p;return emplace<T>(e);}

private:
 void migrate_shared(Table& src,Table& dst,std::size_t row)noexcept{std::size_t a=0,b=0;while(a<src.signature.size()&&b<dst.signature.size()){if(src.signature[a]<dst.signature[b])++a;else if(dst.signature[b]<src.signature[a])++b;else{dst.columns[b]->append_move(*src.columns[a],row);++a;++b;}}}
 void erase_external(Table& t,std::size_t row,std::uint32_t i,ComponentId id)noexcept{if(auto* c=t.side(id))c->set(row,false);if(id<meta_.size()&&meta_[id]&&meta_[id]->sparse)meta_[id]->sparse->erase(i);}
public:
 template<class... T> requires(sizeof...(T)>1 && (Component<Base<T>>&&...) && unique_types<T...> && (std::constructible_from<Base<T>,T&&>&&...)) auto emplace_many(Entity e,T&&... v){
  structural();auto r=checked(e);auto i=idx(e);auto& src=table(r);if((has<Base<T>>(e)||...))throw std::logic_error("component already present");
  auto values=std::tuple<Base<T>...>(std::forward<T>(v)...);std::array<ComponentId,sizeof...(T)> ids{(ensure<Base<T>>(),detail::id<Base<T>>())...};
  auto key=detail::pack_id<AddKey<Base<T>...>>();auto edge=src.pack_add.find(key);Table* destination;if(edge!=src.pack_add.end())destination=edge->second;else{auto sig=src.signature;for(auto id:ids)if(meta_[id]->storage==Storage::Dense)sig.push_back(id);std::sort(sig.begin(),sig.end());destination=get_table(std::move(sig));src.pack_add.emplace(key,destination);}auto& dst=*destination;
  try{std::apply([&](auto&... x){([&]{using U=Base<decltype(x)>;auto& m=*meta_[detail::id<U>()];if(m.storage!=Storage::Dense)non_dense_emplace<U>(m,e,std::move_if_noexcept(x));}(),...);},values);
   if(&src!=&dst){prepare_sides(src,dst,r.row);dst.reserve(dst.entities.size()+1);std::apply([&](auto&... x){([&]{using U=Base<decltype(x)>;if constexpr(dense_safe<U>){if(auto* c=dst.find(detail::id<U>()))static_cast<detail::Column<U>*>(c)->emplace(std::move(x));}}(),...);},values);migrate_shared(src,dst,r.row);finish_move(i,src,dst,r.row);}
  }catch(...){for(auto id:ids)erase_external(src,r.row,i,id);throw;}
  return get<Base<T>...>(e);
 }
 template<Component A,Component B,Component... T> requires unique_types<A,B,T...> std::size_t remove(Entity e){structural();auto r=checked(e);auto i=idx(e);auto& src=table(r);std::array<ComponentId,2+sizeof...(T)> ids{detail::id<A>(),detail::id<B>(),detail::id<T>()...};auto n=std::size_t(has<A>(e))+std::size_t(has<B>(e))+(std::size_t(0)+...+std::size_t(has<T>(e)));auto key=detail::pack_id<RemoveKey<A,B,T...>>();auto edge=src.pack_remove.find(key);Table* destination;if(edge!=src.pack_remove.end())destination=edge->second;else{auto sig=src.signature;std::erase_if(sig,[&](auto id){return std::find(ids.begin(),ids.end(),id)!=ids.end();});destination=get_table(std::move(sig));src.pack_remove.emplace(key,destination);}auto& dst=*destination;if(&src!=&dst){prepare_sides(src,dst,r.row);dst.reserve(dst.entities.size()+1);}for(auto id:ids)erase_external(src,r.row,i,id);if(&src!=&dst){migrate_shared(src,dst,r.row);finish_move(i,src,dst,r.row);}return n;}
 template<Component... T> requires(sizeof...(T)>0 && unique_types<T...> && (std::copy_constructible<T>&&...)) Entity clone(Entity e){if(!all_of<T...>(e))throw std::out_of_range("clone component absent");return create(get<T>(e)...);}
 void clear_components(Entity e){structural();auto r=checked(e);auto i=idx(e);auto& src=table(r);auto& dst=*tables_[0];if(&src!=&dst)dst.reserve(dst.entities.size()+1);for(auto* p:sparse_)p->erase(i);for(auto& [id,c]:src.sidecars)c->set(r.row,false);if(&src!=&dst)finish_move(i,src,dst,r.row);}
private:
 Table* whole_table(std::span<const Entity> es){if(es.empty())return nullptr;auto& t=table(checked(es.front()));if(t.entities.size()!=es.size()||!t.sidecars.empty())return nullptr;for(std::size_t j=0;j<es.size();++j)if(handle(t.entities[j])!=es[j])return nullptr;return &t;}
 void transfer_whole(Table& src,Table& dst)noexcept{auto n=src.entities.size(),base=dst.entities.size();std::size_t a=0,b=0;while(a<src.signature.size()&&b<dst.signature.size()){if(src.signature[a]<dst.signature[b])++a;else if(dst.signature[b]<src.signature[a])++b;else{dst.columns[b]->append_all(*src.columns[a]);++a;++b;}}for(std::size_t j=0;j<n;++j){auto id=src.entities[j];records_[id].table=dst.id;records_[id].row=std::uint32_t(base+j);dst.entities.push_back(id);}for(auto& c:src.columns)c->clear();src.entities.clear();}
 template<Component... T> bool bulk_add_whole(Table& src){std::array<ComponentId,sizeof...(T)> ids{(ensure<T>(),detail::id<T>())...};if(!((meta_[detail::id<T>()]->storage==Storage::Dense)&&...))return false;if((src.find(detail::id<T>())||...))return false;auto sig=src.signature;sig.insert(sig.end(),ids.begin(),ids.end());std::sort(sig.begin(),sig.end());auto& dst=*get_table(std::move(sig));if(!dst.sidecars.empty())return false;auto n=src.entities.size();dst.reserve(dst.entities.size()+n);std::array<detail::ColumnBase*,sizeof...(T)> cols{dst.find(detail::id<T>())...};std::array<std::size_t,sizeof...(T)> counts{};std::size_t k=0;try{([&]{auto j=k++;auto* c=static_cast<detail::Column<T>*>(cols[j]);c->append_default(n,counts[j]);}(),...);}catch(...){for(std::size_t j=0;j<counts.size();++j)while(counts[j]){cols[j]->pop();--counts[j];}throw;}transfer_whole(src,dst);return true;}
 template<Component... T> bool bulk_remove_whole(Table& src){if(!(([&]{auto* m=existing<T>();return m&&m->storage==Storage::Dense;}())&&...))return false;std::array<ComponentId,sizeof...(T)> ids{detail::id<T>()...};auto sig=src.signature;std::erase_if(sig,[&](auto id){return std::find(ids.begin(),ids.end(),id)!=ids.end();});auto& dst=*get_table(std::move(sig));if(&src==&dst)return true;if(!dst.sidecars.empty())return false;dst.reserve(dst.entities.size()+src.entities.size());transfer_whole(src,dst);return true;}
public:
 template<Component... T> requires(sizeof...(T)>0 && unique_types<T...> && (std::default_initializable<T>&&...)) void bulk_add(std::span<const Entity> es){structural();if(auto* t=whole_table(es);t&&bulk_add_whole<T...>(*t))return;validate_batch(es);for(auto e:es){if constexpr(sizeof...(T)>1 && (std::constructible_from<T,T&&>&&...)){if((!has<T>(e)&&...))emplace_many(e,T{}...);else (add<T>(e),...);}else (add<T>(e),...);}}
 template<Component... T> requires(sizeof...(T)>0 && unique_types<T...>) void bulk_remove(std::span<const Entity> es){structural();if(auto* t=whole_table(es);t&&bulk_remove_whole<T...>(*t))return;validate_batch(es);for(auto e:es)remove<T...>(e);}
 template<Component T> bool remove(Entity e){structural();auto r=checked(e);auto i=idx(e);auto& src=table(r);auto id=detail::id<T>();if(auto* c=src.side(id)){if(!c->has(r.row))return false;c->set(r.row,false);return true;}if(!src.find(id)){if(id<meta_.size()&&meta_[id]&&meta_[id]->sparse){auto& p=*meta_[id]->sparse;if(p.has(i)){p.erase(i);return true;}}return false;}auto& edge=transition(src,id,false);auto& dst=*edge.dst;prepare_sides(src,dst,r.row);dst.reserve(dst.entities.size()+1);migrate<false>(src,edge,r.row);finish_move(i,src,dst,r.row);return true;}

private:
 template<Component T> CFECS_INLINE T* get_at(const Record& r,Table& t,std::uint32_t i){auto id=detail::id<T>();if constexpr(dense_safe<T>){if(auto* c=t.find(id))return static_cast<detail::Column<T>*>(c)->data()+r.row;}if constexpr(sidecar_safe<T>){if(auto* c=static_cast<detail::Sidecar<T>*>(t.side(id)))return c->has(r.row)?c->data()+r.row:nullptr;}if(id<meta_.size()&&meta_[id]&&meta_[id]->sparse)return sparse_get<T>(*meta_[id],i);return nullptr;}
 template<class T> static T& required(T* p){if(!p)throw std::out_of_range("component absent or invalid entity");return *p;}
public:
 template<Component T> CFECS_INLINE T* try_get(Entity e){if(meta_.empty())return nullptr;auto i=idx(e);if(i>=records_.size())return nullptr;auto& r=records_[i];if(r.table==nil||r.generation!=std::uint32_t(e>>32))return nullptr;return get_at<T>(r,table(r),i);}
 template<Component A,Component B,Component... T> requires unique_types<A,B,T...> auto try_get(Entity e){auto i=idx(e);if(!valid(e))return std::tuple<A*,B*,T*...>{};auto& r=records_[i];auto& t=table(r);return std::tuple<A*,B*,T*...>{get_at<A>(r,t,i),get_at<B>(r,t,i),get_at<T>(r,t,i)...};}
 template<Component A,Component B,Component... T> requires unique_types<A,B,T...> auto get(Entity e){auto& r=checked(e);auto& t=table(r);auto i=idx(e);return std::tuple<A&,B&,T&...>{required(get_at<A>(r,t,i)),required(get_at<B>(r,t,i)),required(get_at<T>(r,t,i))...};}
 template<Component A,Component B,Component... T> requires unique_types<A,B,T...> auto get(Entity e)const{auto refs=const_cast<World*>(this)->template get<A,B,T...>(e);return std::apply([](auto&...v){return std::tuple<const A&,const B&,const T&...>{v...};},refs);}
 template<Component A,Component B,Component... T> requires unique_types<A,B,T...> auto try_get(Entity e)const{auto ptrs=const_cast<World*>(this)->template try_get<A,B,T...>(e);return std::apply([](auto*...v){return std::tuple<const A*,const B*,const T*...>{v...};},ptrs);}

 template<Component T> const T* try_get(Entity e)const{return const_cast<World*>(this)->try_get<T>(e);}
 template<Component T> bool has(Entity e)const{return try_get<T>(e)!=nullptr;}
 template<Component... T> bool all_of(Entity e)const{return valid(e)&&(has<T>(e)&&...);}
 template<Component... T> bool any_of(Entity e)const{return (has<T>(e)||...);}
 template<Component... T> bool none_of(Entity e)const{return valid(e)&&(!has<T>(e)&&...);}
 template<Component T,class... A> requires std::constructible_from<T,A&&...> && std::is_assignable_v<T&,T&&> T& replace(Entity e,A&&...a){auto& x=get<T>(e);T value(std::forward<A>(a)...);x=std::move(value);return x;}
 template<Component T,class... A> requires std::constructible_from<T,A&&...> && std::is_assignable_v<T&,T&&> T& emplace_or_replace(Entity e,A&&...a){if(auto* p=try_get<T>(e)){T value(std::forward<A>(a)...);*p=std::move(value);return *p;}return emplace<T>(e,std::forward<A>(a)...);}
 template<Component T,class F> requires std::invocable<F&,T&> T& patch(Entity e,F&& f){auto& x=get<T>(e);Guard g(*this);std::invoke(f,x);return x;}
 template<class F> requires std::invocable<F&,Entity> void each_entity(F&& f)const{auto& self=const_cast<World&>(*this);Guard g(self);for(auto& t:tables_)for(auto i:t->entities)std::invoke(f,handle(i));}
 template<Component T> T& get_unchecked(Entity e){auto i=idx(e);auto& r=records_[i];return *get_at<T>(r,table(r),i);}

 template<Component T> CFECS_INLINE T& get(Entity e){auto* p=try_get<T>(e);if(!p)throw std::out_of_range("component absent or invalid entity");return *p;}
 template<Component T> const T& get(Entity e)const{return const_cast<World*>(this)->get<T>(e);}
 template<Component... T> requires((std::default_initializable<T>&&...)&&unique_types<T...>) void bulk_create(std::span<Entity> out){structural();if(out.empty())return;auto& p=plan<T...>();auto& t=*p.table;if(out.size()>nil-records_.size())throw std::length_error("bulk capacity");detail::reserve_more(records_,records_.size()+out.size());t.reserve(t.entities.size()+out.size());if(p.all_dense&&free_==nil&&t.sidecars.empty()){bulk_dense<T...>(p,out,std::index_sequence_for<T...>{});return;}std::size_t done=0;try{for(auto& e:out){e=create_default<T...>();++done;}}catch(...){while(done)destroy(out[--done]);throw;}}
 void validate_batch(std::span<const Entity> es)const {for(auto e:es)if(!valid(e))throw std::out_of_range("invalid batch entity");if(std::is_sorted(es.begin(),es.end())){if(std::adjacent_find(es.begin(),es.end())!=es.end())throw std::invalid_argument("duplicate batch entity");return;}std::vector<Entity> ids(es.begin(),es.end());std::sort(ids.begin(),ids.end());if(std::adjacent_find(ids.begin(),ids.end())!=ids.end())throw std::invalid_argument("duplicate batch entity");}
 void bulk_destroy(std::span<const Entity> es){structural();if(es.empty())return;auto r=checked(es.front());auto& t=table(r);bool whole=t.entities.size()==es.size()&&sparse_.empty();if(whole)for(std::size_t i=0;i<es.size();++i)if(handle(t.entities[i])!=es[i]){whole=false;break;}if(!whole){validate_batch(es);for(auto e:es)destroy(e);return;}for(auto i:t.entities)retire(i);t.entities.clear();for(auto& c:t.columns)c->clear();for(auto& [id,c]:t.sidecars)c->clear();}
 template<class... T> requires(sizeof...(T)>0 && (Component<Base<T>>&&...) && (std::same_as<T,std::remove_reference_t<T>>&&...) && (!std::is_volatile_v<T>&&...) && unique_types<T...>) class Query {
  World& w;
  using Cols=std::tuple<detail::Column<Base<T>>*...>;
  using Sides=std::tuple<detail::Sidecar<Base<T>>*...>;
  using Metas=std::tuple<std::conditional_t<true,Meta*,T>...>;
  struct Match {Table* t;Cols cols;Sides sides;};
  std::vector<Match> matches;std::size_t known=0,epoch=0;Metas meta;bool dense,has_side,has_sparse;
  template<class U> static detail::Column<Base<U>>* column(Table& t){return static_cast<detail::Column<Base<U>>*>(t.find(detail::id<Base<U>>()));}
  template<class U> static detail::Sidecar<Base<U>>* side(Table& t){return static_cast<detail::Sidecar<Base<U>>*>(t.side(detail::id<Base<U>>()));}
  template<class U> static U* at(detail::Column<Base<U>>* c,detail::Sidecar<Base<U>>* s,Meta* m,World& w,std::uint32_t id,std::size_t row){if(c)return c->data()+row;if(s)return s->has(row)?s->data()+row:nullptr;return w.template sparse_get<Base<U>>(*m,id);}
  template<class U,class V> static U& sparse_value(V& v){if constexpr(std::same_as<Base<U>,Base<V>>)return v;else return *v;}
  template<class U> static U* raw(detail::Column<Base<U>>* c,detail::Sidecar<Base<U>>* s){return c?c->data():s->data();}
  template<bool WithEntity,class F,class... U> static void loop(World& w,Table& t,F& f,std::size_t l,std::size_t r,U*... ptr){for(;l<r;++l){if constexpr(WithEntity)std::invoke(f,w.handle(t.entities[l]),ptr[l]...);else std::invoke(f,ptr[l]...);}}
  template<bool WithEntity,class F,std::size_t... I> void run(F& f,std::index_sequence<I...>){refresh();Guard g(w);
   if(dense){for(auto& match:matches){auto& t=*match.t;auto n=t.entities.size();if(n)loop<WithEntity>(w,t,f,0,n,static_cast<T*>(std::get<I>(match.cols)->data())...);}return;}
   if constexpr(sizeof...(T)==1){if(has_sparse){using U=std::tuple_element_t<0,std::tuple<T...>>;auto& m=*std::get<0>(meta);auto scan=[&](auto& pool){if constexpr(tag_safe<Base<U>>){if(pool.tag){for(auto id:pool.ids){auto& v=*pool.get(id);if constexpr(WithEntity)std::invoke(f,w.handle(id),v);else std::invoke(f,v);}return;}}for(std::size_t r=0;r<pool.ids.size();++r){auto& value=pool.values[r];auto& v=sparse_value<U>(value);if constexpr(WithEntity)std::invoke(f,w.handle(pool.ids[r]),v);else std::invoke(f,v);}};if(m.storage==Storage::Stable)scan(static_cast<detail::Sparse<Base<U>,true>&>(*m.sparse));else scan(static_cast<detail::Sparse<Base<U>,false>&>(*m.sparse));return;}}
   if(has_sparse){detail::SparseBase* driver=nullptr;auto consider=[&](Meta* m){if(m->sparse&&(!driver||m->sparse->entities().size()<driver->entities().size()))driver=m->sparse.get();};(consider(std::get<I>(meta)),...);std::size_t candidates=0;for(auto& m:matches)candidates+=m.t->entities.size();
    if(driver&&driver->entities().size()<=candidates/4){for(auto id:driver->entities()){auto& r=w.records_[id];auto& t=w.table(r);auto ptr=std::tuple{w.template get_at<Base<T>>(r,t,id)...};if((std::get<I>(ptr)&&...)){if constexpr(WithEntity)std::invoke(f,w.handle(id),static_cast<T&>(*std::get<I>(ptr))...);else std::invoke(f,static_cast<T&>(*std::get<I>(ptr))...);}}return;}}
   for(auto& match:matches){auto& t=*match.t;auto n=t.entities.size();if(!n)continue;
    if(!has_sparse){if(((std::get<I>(match.sides)&&!std::get<I>(match.sides)->count)||...))continue;auto ptr=std::tuple{raw<T>(std::get<I>(match.cols),std::get<I>(match.sides))...};auto emit=[&](std::size_t l,std::size_t r){loop<WithEntity>(w,t,f,l,r,std::get<I>(ptr)...);};
     if(((!std::get<I>(match.sides)||std::get<I>(match.sides)->count==n)&&...)){emit(0,n);continue;}
     for(std::size_t k=0;k<(n+63)/64;++k){auto bits=(~std::uint64_t(0)&...&(std::get<I>(match.sides)?std::get<I>(match.sides)->bits[k]:~std::uint64_t(0)));if(k==(n-1)/64&&n%64)bits&=(std::uint64_t(1)<<(n%64))-1;if(bits==~std::uint64_t(0)){emit(k*64,k*64+64);continue;}while(bits){auto first=std::countr_zero(bits);auto len=std::countr_one(bits>>first);emit(k*64+first,k*64+first+len);// Adding the lowest set bit clears its entire consecutive run after AND.
      bits&=bits+(bits&(std::uint64_t(0)-bits));}}
    }else{for(std::size_t r=0;r<n;++r){auto id=t.entities[r];auto ptr=std::tuple{at<T>(std::get<I>(match.cols),std::get<I>(match.sides),std::get<I>(meta),w,id,r)...};if((std::get<I>(ptr)&&...)){if constexpr(WithEntity)std::invoke(f,w.handle(id),*std::get<I>(ptr)...);else std::invoke(f,*std::get<I>(ptr)...);}}}
   }
  }
  template<std::size_t... I> void refresh_impl(std::index_sequence<I...>){if(has_side&&epoch!=w.side_epoch_){matches.clear();known=0;epoch=w.side_epoch_;}while(known<w.tables_.size()){auto& t=*w.tables_[known];Cols cols{column<T>(t)...};Sides sides{side<T>(t)...};if(((std::get<I>(cols)!=nullptr||std::get<I>(sides)!=nullptr||std::get<I>(meta)->sparse!=nullptr)&&...))matches.push_back({&t,cols,sides});++known;}}

 public:
  explicit Query(World& x):w(x),meta{&x.template ensure<Base<T>>()...},dense(((x.template ensure<Base<T>>().storage==Storage::Dense)&&...)),has_side(((x.template ensure<Base<T>>().storage==Storage::Sidecar)||...)),has_sparse(((x.template ensure<Base<T>>().sparse!=nullptr)||...)){}
  void refresh(){refresh_impl(std::index_sequence_for<T...>{});}
  template<class F> requires std::invocable<F&,T&...> void each(F&& f){run<false>(f,std::index_sequence_for<T...>{});}
  template<class F> requires std::invocable<F&,Entity,T&...> void each_entity(F&& f){run<true>(f,std::index_sequence_for<T...>{});}
  template<class F> requires std::invocable<F&,std::span<T>...> void chunks(F&& f){if(!dense)throw std::logic_error("chunks require dense components");refresh();Guard g(w);for(auto& m:matches)if(auto n=m.t->entities.size())std::apply([&](auto*... c){std::invoke(f,std::span<T>(c->data(),n)...);},m.cols);}
  template<class... X,class F> requires((Component<Base<X>>&&...)&&std::invocable<F&,T&...>) void each_excluding(F&& f){if(dense&&(([&]{auto* m=w.template existing<Base<X>>();return !m||m->storage==Storage::Dense;}())&&...)){refresh();Guard g(w);for(auto& m:matches){if((m.t->find(detail::id<Base<X>>())||...))continue;auto n=m.t->entities.size();if(n)std::apply([&](auto*... c){loop<false>(w,*m.t,f,0,n,static_cast<T*>(c->data())...);},m.cols);}return;}each_entity([&](Entity e,T&...v){if((!w.template has<Base<X>>(e)&&...))std::invoke(f,v...);});}
  std::size_t count(){std::size_t n=0;if(dense){refresh();for(auto& m:matches)n+=m.t->entities.size();}else each([&](T&...){++n;});return n;}
  template<class... X,class... O,class F> requires((Component<Base<X>>&&...)&&(Component<Base<O>>&&...)&&std::invocable<F&,T&...,O*...>) void each_filtered(Types<X...>,Types<O...>,F&& f){if(dense&&(([&]{auto* m=w.template existing<Base<X>>();return !m||m->storage==Storage::Dense;}())&&...)&&(([&]{auto* m=w.template existing<Base<O>>();return !m||m->storage==Storage::Dense;}())&&...)){refresh();Guard g(w);for(auto& m:matches){if((m.t->find(detail::id<Base<X>>())||...))continue;auto n=m.t->entities.size();if(!n)continue;auto ptr=std::tuple{([&]()->O*{auto* c=column<O>(*m.t);return c?c->data():nullptr;}())...};std::apply([&](auto*... c){std::apply([&](auto*... o){for(std::size_t i=0;i<n;++i)std::invoke(f,static_cast<T&>(c->data()[i])...,(o?o+i:nullptr)...);},ptr);},m.cols);}return;}each_entity([&](Entity e,T&...v){if((!w.template has<Base<X>>(e)&&...))std::invoke(f,v...,static_cast<O*>(w.template try_get<Base<O>>(e))...);});}
  template<class... O,class F> requires((Component<Base<O>>&&...)&&std::invocable<F&,T&...,O*...>) void each_optional(F&& f){if(dense&&(([&]{auto* m=w.template existing<Base<O>>();return !m||m->storage==Storage::Dense;}())&&...)){refresh();Guard g(w);for(auto& m:matches){auto n=m.t->entities.size();if(!n)continue;auto ptr=std::tuple{([&]()->O*{auto* c=column<O>(*m.t);return c?c->data():nullptr;}())...};std::apply([&](auto*... c){std::apply([&](auto*... o){for(std::size_t i=0;i<n;++i)std::invoke(f,static_cast<T&>(c->data()[i])...,(o?o+i:nullptr)...);},ptr);},m.cols);}return;}each_entity([&](Entity e,T&...v){std::invoke(f,v...,static_cast<O*>(w.template try_get<Base<O>>(e))...);});}
 };
 template<class... T> requires(sizeof...(T)>0 && (Component<Base<T>>&&...) && (std::same_as<T,std::remove_reference_t<T>>&&...) && (!std::is_volatile_v<T>&&...) && unique_types<T...>) auto query(){return Query<T...>{*this};}
 template<Component... T> requires(sizeof...(T)>0 && unique_types<T...>) class ReadQuery {
  const World& w;std::optional<Query<const T...>> q;
  bool ready(){if(!q&&(w.template existing<T>()&&...))q.emplace(const_cast<World&>(w));return q.has_value();}
 public:explicit ReadQuery(const World& world):w(world){}
  template<class F> requires std::invocable<F&,const T&...> void each(F&& f){if(ready())q->each(std::forward<F>(f));}
  template<class F> requires std::invocable<F&,Entity,const T&...> void each_entity(F&& f){if(ready())q->each_entity(std::forward<F>(f));}
  template<class F> requires std::invocable<F&,std::span<const T>...> void chunks(F&& f){if(ready())q->chunks(std::forward<F>(f));}
  std::size_t count(){return ready()?q->count():0;}
  template<class... X,class F> void each_excluding(F&& f){if(ready())q->template each_excluding<X...>(std::forward<F>(f));}
  template<class... O,class F> void each_optional(F&& f){if(ready())q->template each_optional<const Base<O>...>(std::forward<F>(f));}
  template<class... X,class... O,class F> void each_filtered(Types<X...> x,Types<O...>,F&& f){if(ready())q->each_filtered(x,Types<const Base<O>...>{},std::forward<F>(f));}
 };
 template<class... T> requires(sizeof...(T)>0 && (Component<Base<T>>&&...) && unique_types<T...>) auto query()const{return ReadQuery<Base<T>...>{*this};}
 template<class... T,class F> requires std::invocable<F&,T&...> void each(F&& f){auto id=detail::pack_id<QueryKey<T...>>();if(id>=queries_.size())queries_.resize(id+1);if(!queries_[id])queries_[id]=std::make_shared<Query<T...>>(*this);static_cast<Query<T...>*>(queries_[id].get())->each(std::forward<F>(f));}
 template<class... T,class... F> requires((std::invocable<F&,T&...>)&&...) void fused_each(F&&... f){each<T...>([&](T&...v){(std::invoke(f,v...),...);});}
 template<class F> requires std::invocable<F&,World&> SystemId add_system(F&& f){if(updating_)throw std::logic_error("system mutation during update");systems_.push_back({std::move_only_function<void(World&)>(std::forward<F>(f)),true});order_dirty=true;return systems_.size()-1;}
 template<class... T,class F> requires std::invocable<F&,T&...> SystemId system(F&& f){auto q=query<T...>();return add_system([q=std::move(q),f=std::forward<F>(f)](World&)mutable{q.each(f);});}
 void enable(SystemId i,bool on=true){if(updating_)throw std::logic_error("system mutation during update");auto& s=systems_.at(i);if(!s.fn)throw std::out_of_range("removed system");s.enabled=on;}
 void remove_system(SystemId i){if(updating_)throw std::logic_error("system mutation during update");systems_.at(i).fn=nullptr;order_dirty=true;}
 void set_system_order(SystemId i,int order){if(updating_)throw std::logic_error("system mutation during update");auto& s=systems_.at(i);if(!s.fn)throw std::out_of_range("removed system");s.order=order;custom_order=true;order_dirty=true;}
 void update(){structural();if(updating_||flushing_)throw std::logic_error("recursive update");updating_=true;try{if(custom_order){if(order_dirty){system_order_.clear();for(SystemId i=0;i<systems_.size();++i)if(systems_[i].fn)system_order_.push_back(i);std::stable_sort(system_order_.begin(),system_order_.end(),[&](auto a,auto b){return systems_[a].order<systems_[b].order;});order_dirty=false;}for(auto i:system_order_){auto& s=systems_[i];if(s.enabled&&s.fn)s.fn(*this);}}else for(auto& s:systems_)if(s.enabled&&s.fn)s.fn(*this);}catch(...){updating_=false;throw;}updating_=false;flush();}
 template<class F> requires std::invocable<F&,World&> void defer(F&& f){deferred_.emplace_back(std::forward<F>(f));}
 void flush(){structural();if(flushing_)throw std::logic_error("recursive flush");flushing_=true;auto n=deferred_.size();std::size_t done=0;try{while(done<n){auto f=std::move(deferred_[done++]);f(*this);}}catch(...){deferred_.erase(deferred_.begin(),deferred_.begin()+done);flushing_=false;throw;}deferred_.erase(deferred_.begin(),deferred_.begin()+done);flushing_=false;}
 std::size_t bytes()const noexcept{std::size_t n=sizeof(*this)+records_.capacity()*sizeof(Record)+tables_.capacity()*sizeof(void*)+meta_.capacity()*sizeof(void*)+plans_.capacity()*sizeof(void*)+sparse_.capacity()*sizeof(void*)+systems_.capacity()*sizeof(System)+system_order_.capacity()*sizeof(SystemId)+deferred_.capacity()*sizeof(std::move_only_function<void(World&)>);for(auto& m:meta_)if(m){n+=sizeof(Meta);if(m->sparse)n+=m->sparse->bytes();}for(auto& t:tables_){n+=sizeof(Table)+t->signature.capacity()*4+t->columns.capacity()*sizeof(void*)+t->entities.capacity()*4;for(auto& [id,e]:t->add)n+=sizeof(e);for(auto& [id,e]:t->remove)n+=sizeof(e);n+=(t->pack_add.size()+t->pack_remove.size())*(sizeof(std::size_t)+sizeof(Table*));for(auto& c:t->columns)n+=c->bytes();for(auto& [id,c]:t->sidecars)n+=c->bytes();}for(auto& p:plans_)if(p)n+=sizeof(Plan)+p->columns.capacity()*sizeof(void*);return n;}
};
} // namespace cfecs

#undef CFECS_INLINE
