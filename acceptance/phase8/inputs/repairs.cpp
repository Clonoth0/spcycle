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
void edit_00_0(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->a=n1;
n1->b=n0;
n3->c=n3;
if(drop) n1.reset();
checkpoint();
}
void edit_00_1(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->c=n1;
n1->b=n0;
if(!drop) n1->c.reset();
if(drop) n1.reset();
checkpoint();
}
void edit_00_2(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->a=n1;
n1->c=n0;
n2->c=n1;
if(drop) n1.reset();
checkpoint();
}
void edit_01_0(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->b=n1;
n1->a=n2;
n2->c=n0;
n3->c=n3;
if(drop) n1.reset();
checkpoint();
}
void edit_01_1(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->b=n1;
n1->c=n2;
n2->a=n0;
if(!drop) n1->b.reset();
if(drop) n1.reset();
checkpoint();
}
void edit_01_2(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->a=n1;
n1->c=n2;
n2->b=n0;
n2->c=n1;
if(drop) n1.reset();
checkpoint();
}
void edit_02_0(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->b=n1;
n0->c=n1;
n1->a=n0;
n3->c=n3;
if(drop) n2.reset();
checkpoint();
}
void edit_02_1(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->b=n1;
n0->c=n1;
n1->a=n0;
if(!drop) n1->b.reset();
if(drop) n2.reset();
checkpoint();
}
void edit_02_2(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->a=n1;
n0->b=n1;
n1->c=n0;
n2->c=n1;
if(drop) n2.reset();
checkpoint();
}
void edit_03_0(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->c=n1;
n1->a=n0;
n0->a=n2;
n2->b=n0;
n3->b=n3;
if(drop) n1.reset();
checkpoint();
}
void edit_03_1(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->a=n1;
n1->b=n0;
n0->b=n2;
n2->c=n0;
if(!drop) n1->a.reset();
if(drop) n1.reset();
checkpoint();
}
void edit_03_2(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->c=n1;
n1->b=n0;
n0->b=n2;
n2->a=n0;
n2->b=n1;
if(drop) n1.reset();
checkpoint();
}
void edit_04_0(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->c=n1;
n1->b=n2;
n2->c=n1;
n3->a=n3;
if(drop) n1.reset();
checkpoint();
}
void edit_04_1(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->a=n1;
n1->c=n2;
n2->a=n1;
if(!drop) n1->a.reset();
if(drop) n1.reset();
checkpoint();
}
void edit_04_2(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->a=n1;
n1->b=n2;
n2->a=n1;
n2->b=n1;
if(drop) n1.reset();
checkpoint();
}
void edit_05_0(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->a=n1;
n1->b=n2;
n2->c=n1;
n2->a=n0;
n3->c=n3;
if(drop) n2.reset();
checkpoint();
}
void edit_05_1(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->c=n1;
n1->a=n2;
n2->b=n1;
n2->c=n0;
if(!drop) n1->a.reset();
if(drop) n2.reset();
checkpoint();
}
void edit_05_2(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->c=n1;
n1->a=n2;
n2->b=n1;
n2->c=n0;
n2->c=n1;
if(drop) n2.reset();
checkpoint();
}
void edit_06_0(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->b=n1;
n1->c=n0;
n2->a=n2;
n3->a=n3;
if(drop) n1.reset();
checkpoint();
}
void edit_06_1(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->b=n1;
n1->c=n0;
n2->a=n2;
if(!drop) n1->b.reset();
if(drop) n1.reset();
checkpoint();
}
void edit_06_2(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->b=n1;
n1->a=n0;
n2->c=n2;
n2->a=n1;
if(drop) n1.reset();
checkpoint();
}
void edit_07_0(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->a=n1;
n1->b=n0;
n1->c=n2;
n2->b=n3;
n3->a=n2;
n3->c=n3;
if(drop) n1.reset();
checkpoint();
}
void edit_07_1(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->b=n1;
n1->a=n0;
n1->c=n2;
n2->a=n3;
n3->b=n2;
if(!drop) n1->b.reset();
if(drop) n1.reset();
checkpoint();
}
void edit_07_2(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->c=n1;
n1->b=n0;
n1->a=n2;
n2->b=n3;
n3->c=n2;
n2->b=n1;
if(drop) n1.reset();
checkpoint();
}
void edit_08_0(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->b=n1;
n1->a=n2;
n2->c=n3;
n3->a=n0;
n3->c=n3;
if(drop) n2.reset();
checkpoint();
}
void edit_08_1(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->b=n1;
n1->a=n2;
n2->c=n3;
n3->a=n0;
if(!drop) n1->b.reset();
if(drop) n2.reset();
checkpoint();
}
void edit_08_2(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->a=n1;
n1->c=n2;
n2->b=n3;
n3->c=n0;
n2->c=n1;
if(drop) n2.reset();
checkpoint();
}
void edit_09_0(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->c=n1;
n1->b=n0;
n1->c=n2;
n2->b=n0;
n3->b=n3;
if(drop) n1.reset();
checkpoint();
}
void edit_09_1(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->c=n1;
n1->a=n0;
n1->c=n2;
n2->a=n0;
if(!drop) n1->c.reset();
if(drop) n1.reset();
checkpoint();
}
void edit_09_2(bool drop){
auto n0=std::make_shared<N>(); WATCH(n0);
auto n1=std::make_shared<N>(); WATCH(n1);
auto n2=std::make_shared<N>(); WATCH(n2);
auto n3=std::make_shared<N>(); WATCH(n3);
n0->c=n1;
n1->a=n0;
n1->c=n2;
n2->a=n0;
n2->b=n1;
if(drop) n1.reset();
checkpoint();
}
#ifdef NATIVE
int main(int argc,char** argv) {
if(argc<3) return 2;
std::string e=argv[1]; int x=std::atoi(argv[2]),y=argc>3?std::atoi(argv[3]):0;
if(e=="edit_00_0") edit_00_0(x!=0); else
if(e=="edit_00_1") edit_00_1(x!=0); else
if(e=="edit_00_2") edit_00_2(x!=0); else
if(e=="edit_01_0") edit_01_0(x!=0); else
if(e=="edit_01_1") edit_01_1(x!=0); else
if(e=="edit_01_2") edit_01_2(x!=0); else
if(e=="edit_02_0") edit_02_0(x!=0); else
if(e=="edit_02_1") edit_02_1(x!=0); else
if(e=="edit_02_2") edit_02_2(x!=0); else
if(e=="edit_03_0") edit_03_0(x!=0); else
if(e=="edit_03_1") edit_03_1(x!=0); else
if(e=="edit_03_2") edit_03_2(x!=0); else
if(e=="edit_04_0") edit_04_0(x!=0); else
if(e=="edit_04_1") edit_04_1(x!=0); else
if(e=="edit_04_2") edit_04_2(x!=0); else
if(e=="edit_05_0") edit_05_0(x!=0); else
if(e=="edit_05_1") edit_05_1(x!=0); else
if(e=="edit_05_2") edit_05_2(x!=0); else
if(e=="edit_06_0") edit_06_0(x!=0); else
if(e=="edit_06_1") edit_06_1(x!=0); else
if(e=="edit_06_2") edit_06_2(x!=0); else
if(e=="edit_07_0") edit_07_0(x!=0); else
if(e=="edit_07_1") edit_07_1(x!=0); else
if(e=="edit_07_2") edit_07_2(x!=0); else
if(e=="edit_08_0") edit_08_0(x!=0); else
if(e=="edit_08_1") edit_08_1(x!=0); else
if(e=="edit_08_2") edit_08_2(x!=0); else
if(e=="edit_09_0") edit_09_0(x!=0); else
if(e=="edit_09_1") edit_09_1(x!=0); else
if(e=="edit_09_2") edit_09_2(x!=0); else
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
