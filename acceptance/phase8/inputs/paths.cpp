#include <memory>
#include <utility>
#ifdef NATIVE
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>
struct N;
std::vector<std::weak_ptr<N>> probes;
unsigned snapshot;
unsigned live(){unsigned bits=0; for(unsigned i=0;i<probes.size();++i) if(!probes[i].expired()) bits|=1u<<i; return bits;}
#define WATCH(x) probes.emplace_back(x)
#else
#define WATCH(x)
#endif
struct N {
#if MASK & 1
std::weak_ptr<N> a;
#else
std::shared_ptr<N> a;
#endif
#if MASK & 2
std::weak_ptr<N> b;
#else
std::shared_ptr<N> b;
#endif
#if MASK & 4
std::weak_ptr<N> c;
#else
std::shared_ptr<N> c;
#endif
std::weak_ptr<N> w;
};
void checkpoint(){
#ifdef NATIVE
snapshot=live();
#endif
}

int half(int x){return x/2;}
int odd(int x){return (x & 1);}
void path_range_0_clear(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(x < 3) p->a=q;
if(x >= 3) q->b=p;
}
void path_range_0_ring(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(x < 3) p->a=q;
if(x == 2) q->b=p;
}
void path_range_1_clear(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(x == 5) p->a=q;
if(x < 5) q->b=p;
}
void path_range_1_ring(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(x == 5) p->a=q;
if(x > 4) q->b=p;
}
void path_range_2_clear(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(x <= 1) p->a=q;
if(x > 2) q->b=p;
}
void path_range_2_ring(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(x <= 1) p->a=q;
if(x < 1) q->b=p;
}
void path_relation_0_clear(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(x < y) p->a=q;
if(y <= x) q->b=p;
}
void path_relation_0_ring(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(x < y) p->a=q;
if(y == x+1) q->b=p;
}
void path_relation_1_clear(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(x+y==7) p->a=q;
if(x+y<7) q->b=p;
}
void path_relation_1_ring(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(x+y==7) p->a=q;
if(y>x) q->b=p;
}
void path_relation_2_clear(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(x-y==2) p->a=q;
if(y>=x) q->b=p;
}
void path_relation_2_ring(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(x-y==2) p->a=q;
if(x>3) q->b=p;
}
void path_cast_0_clear(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(static_cast<unsigned>(x-y)>8u) p->a=q;
if(x>=y) q->b=p;
}
void path_cast_0_ring(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(static_cast<unsigned>(x-y)>8u) p->a=q;
if(x<y) q->b=p;
}
void path_cast_1_clear(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(static_cast<unsigned char>(x-y)==255) p->a=q;
if(x==y) q->b=p;
}
void path_cast_1_ring(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(static_cast<unsigned char>(x-y)==255) p->a=q;
if(y==x+1) q->b=p;
}
void path_cast_2_clear(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(static_cast<int>(static_cast<unsigned char>(y+252))<4) p->a=q;
if(y<4) q->b=p;
}
void path_cast_2_ring(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(static_cast<int>(static_cast<unsigned char>(y+252))<4) p->a=q;
if(y>4) q->b=p;
}
void path_bits_0_clear(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if((x&3)==1) p->a=q;
if((x&1)==0) q->b=p;
}
void path_bits_0_ring(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if((x&3)==1) p->a=q;
if((x|2)==3) q->b=p;
}
void path_bits_1_clear(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if((x^y)==7) p->a=q;
if(x==y) q->b=p;
}
void path_bits_1_ring(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if((x^y)==7) p->a=q;
if((x&y)==0) q->b=p;
}
void path_bits_2_clear(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if((1u<<x)==8u) p->a=q;
if((x&1)==0) q->b=p;
}
void path_bits_2_ring(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if((1u<<x)==8u) p->a=q;
if((x&2)==2) q->b=p;
}
void path_call_0_clear(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(half(x)==2) p->a=q;
if(x<4) q->b=p;
}
void path_call_0_ring(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(half(x)==2) p->a=q;
if(x==5) q->b=p;
}
void path_call_1_clear(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(odd(x)==1) p->a=q;
if(half(x)*2==x) q->b=p;
}
void path_call_1_ring(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(odd(x)==1) p->a=q;
if(x>3) q->b=p;
}
void path_call_2_clear(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(half(x+y)==1) p->a=q;
if(x+y>3) q->b=p;
}
void path_call_2_ring(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(half(x+y)==1) p->a=q;
if(x==y) q->b=p;
}
void path_defined_0_clear(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(x!=0 && 12/x==4) p->a=q;
if(x==0) q->b=p;
}
void path_defined_0_ring(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(x!=0 && 12/x==4) p->a=q;
if(x>=3) q->b=p;
}
void path_defined_1_clear(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(y!=0 && x%y==2) p->a=q;
if(x<2) q->b=p;
}
void path_defined_1_ring(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(y!=0 && x%y==2) p->a=q;
if(x==5) q->b=p;
}
void path_defined_2_clear(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(x<=4 && (x<<2)==12) p->a=q;
if(x>4) q->b=p;
}
void path_defined_2_ring(int x,int y){
if(x<0 || x>7 || y<0 || y>7) return;
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
if(x<=4 && (x<<2)==12) p->a=q;
if((x-1)==2) q->b=p;
}
#ifdef NATIVE
int main(int argc,char** argv) {
if(argc<3) return 2;
std::string e=argv[1]; int x=std::atoi(argv[2]),y=argc>3?std::atoi(argv[3]):0;
if(e=="path_range_0_clear") path_range_0_clear(x,y); else
if(e=="path_range_0_ring") path_range_0_ring(x,y); else
if(e=="path_range_1_clear") path_range_1_clear(x,y); else
if(e=="path_range_1_ring") path_range_1_ring(x,y); else
if(e=="path_range_2_clear") path_range_2_clear(x,y); else
if(e=="path_range_2_ring") path_range_2_ring(x,y); else
if(e=="path_relation_0_clear") path_relation_0_clear(x,y); else
if(e=="path_relation_0_ring") path_relation_0_ring(x,y); else
if(e=="path_relation_1_clear") path_relation_1_clear(x,y); else
if(e=="path_relation_1_ring") path_relation_1_ring(x,y); else
if(e=="path_relation_2_clear") path_relation_2_clear(x,y); else
if(e=="path_relation_2_ring") path_relation_2_ring(x,y); else
if(e=="path_cast_0_clear") path_cast_0_clear(x,y); else
if(e=="path_cast_0_ring") path_cast_0_ring(x,y); else
if(e=="path_cast_1_clear") path_cast_1_clear(x,y); else
if(e=="path_cast_1_ring") path_cast_1_ring(x,y); else
if(e=="path_cast_2_clear") path_cast_2_clear(x,y); else
if(e=="path_cast_2_ring") path_cast_2_ring(x,y); else
if(e=="path_bits_0_clear") path_bits_0_clear(x,y); else
if(e=="path_bits_0_ring") path_bits_0_ring(x,y); else
if(e=="path_bits_1_clear") path_bits_1_clear(x,y); else
if(e=="path_bits_1_ring") path_bits_1_ring(x,y); else
if(e=="path_bits_2_clear") path_bits_2_clear(x,y); else
if(e=="path_bits_2_ring") path_bits_2_ring(x,y); else
if(e=="path_call_0_clear") path_call_0_clear(x,y); else
if(e=="path_call_0_ring") path_call_0_ring(x,y); else
if(e=="path_call_1_clear") path_call_1_clear(x,y); else
if(e=="path_call_1_ring") path_call_1_ring(x,y); else
if(e=="path_call_2_clear") path_call_2_clear(x,y); else
if(e=="path_call_2_ring") path_call_2_ring(x,y); else
if(e=="path_defined_0_clear") path_defined_0_clear(x,y); else
if(e=="path_defined_0_ring") path_defined_0_ring(x,y); else
if(e=="path_defined_1_clear") path_defined_1_clear(x,y); else
if(e=="path_defined_1_ring") path_defined_1_ring(x,y); else
if(e=="path_defined_2_clear") path_defined_2_clear(x,y); else
if(e=="path_defined_2_ring") path_defined_2_ring(x,y); else
return 3;
unsigned retained=live(), arcs=0;
for(unsigned i=0;i<probes.size();++i) if(auto p=probes[i].lock())
 for(unsigned j=0;j<probes.size();++j) if(auto q=probes[j].lock()){
 bool edge=false;
#if !(MASK & 1)
 edge |= p->a==q;
#endif
#if !(MASK & 2)
 edge |= p->b==q;
#endif
#if !(MASK & 4)
 edge |= p->c==q;
#endif
 if(edge) arcs |= 1u<<(4*i+j);
}
std::cout<<snapshot<<" "<<retained<<" "<<arcs<<"\n";
for(auto& p:probes) if(auto n=p.lock()){n->a.reset(); n->b.reset(); n->c.reset();}
return live()!=0;
}
#endif
