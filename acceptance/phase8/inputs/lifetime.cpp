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
void core_00(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
p.reset();
checkpoint();
}
void core_01(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
p=q; q.reset();
checkpoint();
}
void core_02(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
auto k=p; p.reset(); q.reset();
checkpoint();
}
void core_03(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
q=std::move(p);
checkpoint();
}
void core_04(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
auto k=std::move(q); p=k; k.reset();
checkpoint();
}
void core_05(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
p->a=q; q.reset();
checkpoint();
}
void core_06(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
p->a=q; p.reset();
checkpoint();
}
void core_07(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
p->a=q; p->a=p; q.reset();
checkpoint();
}
void core_08(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
q->b=p; p->a=q; p.reset(); q.reset();
checkpoint();
}
void core_09(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
p->a=q; q->b=p; p->a.reset();
checkpoint();
}
void core_10(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
p->a=q; q->a=q; q.reset();
checkpoint();
}
void core_11(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
p->a=p; p->b=q; p.reset(); q.reset();
checkpoint();
}
void core_12(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
q->a=p; q->b=p; p.reset(); q->a.reset();
checkpoint();
}
void core_13(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
p->a=q; auto k=p->a; p.reset(); q.reset();
checkpoint();
}
void core_14(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
p->a=q; auto k=p->a; p->a.reset(); q=k; k.reset();
checkpoint();
}
void core_15(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
p->a=q; q->a=p; {auto k=q; q.reset(); k->a.reset();}
checkpoint();
}
void core_16(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
{auto k=p; p.reset(); k->b=q; q.reset();}
checkpoint();
}
void core_17(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
{auto k=q; q.reset(); k->a=k;}
checkpoint();
}
void core_18(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
std::shared_ptr<N> k(p,p.get()); p.reset(); q.reset();
checkpoint();
}
void core_19(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
std::shared_ptr<N> k(p,q.get()); p.reset();
checkpoint();
}
void core_20(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
std::shared_ptr<N> k(q,nullptr); q.reset(); p.reset();
checkpoint();
}
void core_21(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
std::shared_ptr<N> k(p,p.get()); k->b=q; q.reset(); p.reset();
checkpoint();
}
void core_22(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
p->a=q; auto k=std::move(p); q.reset(); k->a.reset();
checkpoint();
}
void core_23(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
p->a=q; q->b=p; auto k=std::move(q); k->b.reset(); p.reset();
checkpoint();
}
void weak_00(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
std::weak_ptr<N> w=p; p.reset(); auto k=w.lock();
checkpoint();
}
void weak_01(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
std::weak_ptr<N> w=q; auto k=w.lock(); q.reset();
checkpoint();
}
void weak_02(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
std::weak_ptr<N> w=q; {auto k=w.lock(); q.reset();}
checkpoint();
}
void weak_03(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
p->w=q; q.reset(); if(auto k=p->w.lock()){k->a=k;}
checkpoint();
}
void weak_04(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
p->w=q; if(auto k=p->w.lock()){q.reset(); k->a=k;}
checkpoint();
}
void weak_05(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
std::weak_ptr<N> w=q; bool was=w.expired(); q.reset(); if(!was){auto k=w.lock(); if(k) k->a=k;}
checkpoint();
}
void weak_06(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
p->w=q; auto w=p->w; p.reset(); auto k=w.lock(); q.reset();
checkpoint();
}
void weak_07(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
p->w=q; p->w=p; q.reset(); auto k=p->w.lock(); p.reset();
checkpoint();
}
void weak_08(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
p->a=q; q->w=p; auto k=q->w.lock(); p.reset(); q.reset();
checkpoint();
}
void weak_09(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
p->w=q; auto k=p->w.lock(); p->w.reset(); q.reset(); p.reset();
checkpoint();
}
void weak_10(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
std::weak_ptr<N> w=p; w=q; p.reset(); q.reset(); auto k=w.lock();
checkpoint();
}
void weak_11(){
auto p=std::make_shared<N>(); WATCH(p);
auto q=std::make_shared<N>(); WATCH(q);
p->w=q; auto k=p->w.lock(); q.reset(); k.reset(); if(p->w.expired()) p->a=p;
checkpoint();
}
#ifdef NATIVE
int main(int argc,char** argv) {
if(argc<3) return 2;
std::string e=argv[1]; int x=std::atoi(argv[2]),y=argc>3?std::atoi(argv[3]):0;
if(e=="core_00") core_00(); else
if(e=="core_01") core_01(); else
if(e=="core_02") core_02(); else
if(e=="core_03") core_03(); else
if(e=="core_04") core_04(); else
if(e=="core_05") core_05(); else
if(e=="core_06") core_06(); else
if(e=="core_07") core_07(); else
if(e=="core_08") core_08(); else
if(e=="core_09") core_09(); else
if(e=="core_10") core_10(); else
if(e=="core_11") core_11(); else
if(e=="core_12") core_12(); else
if(e=="core_13") core_13(); else
if(e=="core_14") core_14(); else
if(e=="core_15") core_15(); else
if(e=="core_16") core_16(); else
if(e=="core_17") core_17(); else
if(e=="core_18") core_18(); else
if(e=="core_19") core_19(); else
if(e=="core_20") core_20(); else
if(e=="core_21") core_21(); else
if(e=="core_22") core_22(); else
if(e=="core_23") core_23(); else
if(e=="weak_00") weak_00(); else
if(e=="weak_01") weak_01(); else
if(e=="weak_02") weak_02(); else
if(e=="weak_03") weak_03(); else
if(e=="weak_04") weak_04(); else
if(e=="weak_05") weak_05(); else
if(e=="weak_06") weak_06(); else
if(e=="weak_07") weak_07(); else
if(e=="weak_08") weak_08(); else
if(e=="weak_09") weak_09(); else
if(e=="weak_10") weak_10(); else
if(e=="weak_11") weak_11(); else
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
