#include <memory>
struct S{std::shared_ptr<S> f0; std::shared_ptr<S> f1; std::shared_ptr<S> f2; std::shared_ptr<S> f3; std::shared_ptr<S> f4; std::shared_ptr<S> f5;};
void stress_branch_1(bool b0){
auto x=std::make_shared<S>();
if(b0) x->f0=x;
}
void stress_branch_2(bool b0, bool b1){
auto x=std::make_shared<S>();
if(b0) x->f0=x;
if(b1) x->f1=x;
}
void stress_branch_3(bool b0, bool b1, bool b2){
auto x=std::make_shared<S>();
if(b0) x->f0=x;
if(b1) x->f1=x;
if(b2) x->f2=x;
}
void stress_branch_4(bool b0, bool b1, bool b2, bool b3){
auto x=std::make_shared<S>();
if(b0) x->f0=x;
if(b1) x->f1=x;
if(b2) x->f2=x;
if(b3) x->f3=x;
}
void stress_branch_5(bool b0, bool b1, bool b2, bool b3, bool b4){
auto x=std::make_shared<S>();
if(b0) x->f0=x;
if(b1) x->f1=x;
if(b2) x->f2=x;
if(b3) x->f3=x;
if(b4) x->f4=x;
}
void stress_branch_6(bool b0, bool b1, bool b2, bool b3, bool b4, bool b5){
auto x=std::make_shared<S>();
if(b0) x->f0=x;
if(b1) x->f1=x;
if(b2) x->f2=x;
if(b3) x->f3=x;
if(b4) x->f4=x;
if(b5) x->f5=x;
}
void stress_loop_0(){
auto x=std::make_shared<S>();
for(int i=0;i<0;++i) x->f0=x;
}
void stress_loop_1(){
auto x=std::make_shared<S>();
for(int i=0;i<1;++i) x->f0=x;
}
void stress_loop_3(){
auto x=std::make_shared<S>();
for(int i=0;i<3;++i) x->f0=x;
}
void stress_loop_5(){
auto x=std::make_shared<S>();
for(int i=0;i<5;++i) x->f0=x;
}
void stress_loop_6(){
auto x=std::make_shared<S>();
for(int i=0;i<6;++i) x->f0=x;
}
void stress_loop_9(){
auto x=std::make_shared<S>();
for(int i=0;i<9;++i) x->f0=x;
}
void stress_depth_2_1(std::shared_ptr<S> p){p->f0=p;}
void stress_depth_2(){
auto x=std::make_shared<S>();
stress_depth_2_1(x);
}
void stress_depth_4_1(std::shared_ptr<S> p){p->f0=p;}
void stress_depth_4_2(std::shared_ptr<S> p){stress_depth_4_1(p);}
void stress_depth_4_3(std::shared_ptr<S> p){stress_depth_4_2(p);}
void stress_depth_4(){
auto x=std::make_shared<S>();
stress_depth_4_3(x);
}
void stress_depth_8_1(std::shared_ptr<S> p){p->f0=p;}
void stress_depth_8_2(std::shared_ptr<S> p){stress_depth_8_1(p);}
void stress_depth_8_3(std::shared_ptr<S> p){stress_depth_8_2(p);}
void stress_depth_8_4(std::shared_ptr<S> p){stress_depth_8_3(p);}
void stress_depth_8_5(std::shared_ptr<S> p){stress_depth_8_4(p);}
void stress_depth_8_6(std::shared_ptr<S> p){stress_depth_8_5(p);}
void stress_depth_8_7(std::shared_ptr<S> p){stress_depth_8_6(p);}
void stress_depth_8(){
auto x=std::make_shared<S>();
stress_depth_8_7(x);
}
void stress_depth_12_1(std::shared_ptr<S> p){p->f0=p;}
void stress_depth_12_2(std::shared_ptr<S> p){stress_depth_12_1(p);}
void stress_depth_12_3(std::shared_ptr<S> p){stress_depth_12_2(p);}
void stress_depth_12_4(std::shared_ptr<S> p){stress_depth_12_3(p);}
void stress_depth_12_5(std::shared_ptr<S> p){stress_depth_12_4(p);}
void stress_depth_12_6(std::shared_ptr<S> p){stress_depth_12_5(p);}
void stress_depth_12_7(std::shared_ptr<S> p){stress_depth_12_6(p);}
void stress_depth_12_8(std::shared_ptr<S> p){stress_depth_12_7(p);}
void stress_depth_12_9(std::shared_ptr<S> p){stress_depth_12_8(p);}
void stress_depth_12_10(std::shared_ptr<S> p){stress_depth_12_9(p);}
void stress_depth_12_11(std::shared_ptr<S> p){stress_depth_12_10(p);}
void stress_depth_12(){
auto x=std::make_shared<S>();
stress_depth_12_11(x);
}
void stress_depth_16_1(std::shared_ptr<S> p){p->f0=p;}
void stress_depth_16_2(std::shared_ptr<S> p){stress_depth_16_1(p);}
void stress_depth_16_3(std::shared_ptr<S> p){stress_depth_16_2(p);}
void stress_depth_16_4(std::shared_ptr<S> p){stress_depth_16_3(p);}
void stress_depth_16_5(std::shared_ptr<S> p){stress_depth_16_4(p);}
void stress_depth_16_6(std::shared_ptr<S> p){stress_depth_16_5(p);}
void stress_depth_16_7(std::shared_ptr<S> p){stress_depth_16_6(p);}
void stress_depth_16_8(std::shared_ptr<S> p){stress_depth_16_7(p);}
void stress_depth_16_9(std::shared_ptr<S> p){stress_depth_16_8(p);}
void stress_depth_16_10(std::shared_ptr<S> p){stress_depth_16_9(p);}
void stress_depth_16_11(std::shared_ptr<S> p){stress_depth_16_10(p);}
void stress_depth_16_12(std::shared_ptr<S> p){stress_depth_16_11(p);}
void stress_depth_16_13(std::shared_ptr<S> p){stress_depth_16_12(p);}
void stress_depth_16_14(std::shared_ptr<S> p){stress_depth_16_13(p);}
void stress_depth_16_15(std::shared_ptr<S> p){stress_depth_16_14(p);}
void stress_depth_16(){
auto x=std::make_shared<S>();
stress_depth_16_15(x);
}
void stress_depth_20_1(std::shared_ptr<S> p){p->f0=p;}
void stress_depth_20_2(std::shared_ptr<S> p){stress_depth_20_1(p);}
void stress_depth_20_3(std::shared_ptr<S> p){stress_depth_20_2(p);}
void stress_depth_20_4(std::shared_ptr<S> p){stress_depth_20_3(p);}
void stress_depth_20_5(std::shared_ptr<S> p){stress_depth_20_4(p);}
void stress_depth_20_6(std::shared_ptr<S> p){stress_depth_20_5(p);}
void stress_depth_20_7(std::shared_ptr<S> p){stress_depth_20_6(p);}
void stress_depth_20_8(std::shared_ptr<S> p){stress_depth_20_7(p);}
void stress_depth_20_9(std::shared_ptr<S> p){stress_depth_20_8(p);}
void stress_depth_20_10(std::shared_ptr<S> p){stress_depth_20_9(p);}
void stress_depth_20_11(std::shared_ptr<S> p){stress_depth_20_10(p);}
void stress_depth_20_12(std::shared_ptr<S> p){stress_depth_20_11(p);}
void stress_depth_20_13(std::shared_ptr<S> p){stress_depth_20_12(p);}
void stress_depth_20_14(std::shared_ptr<S> p){stress_depth_20_13(p);}
void stress_depth_20_15(std::shared_ptr<S> p){stress_depth_20_14(p);}
void stress_depth_20_16(std::shared_ptr<S> p){stress_depth_20_15(p);}
void stress_depth_20_17(std::shared_ptr<S> p){stress_depth_20_16(p);}
void stress_depth_20_18(std::shared_ptr<S> p){stress_depth_20_17(p);}
void stress_depth_20_19(std::shared_ptr<S> p){stress_depth_20_18(p);}
void stress_depth_20(){
auto x=std::make_shared<S>();
stress_depth_20_19(x);
}
void stress_scc_2(){
auto x=std::make_shared<S>();
auto p1=std::make_shared<S>();
x->f0=p1;
p1->f0=x;
}
void stress_scc_3(){
auto x=std::make_shared<S>();
auto p1=std::make_shared<S>();
auto p2=std::make_shared<S>();
x->f0=p1;
p1->f0=p2;
p2->f0=x;
}
void stress_scc_5(){
auto x=std::make_shared<S>();
auto p1=std::make_shared<S>();
auto p2=std::make_shared<S>();
auto p3=std::make_shared<S>();
auto p4=std::make_shared<S>();
x->f0=p1;
p1->f0=p2;
p2->f0=p3;
p3->f0=p4;
p4->f0=x;
}
void stress_scc_7(){
auto x=std::make_shared<S>();
auto p1=std::make_shared<S>();
auto p2=std::make_shared<S>();
auto p3=std::make_shared<S>();
auto p4=std::make_shared<S>();
auto p5=std::make_shared<S>();
auto p6=std::make_shared<S>();
x->f0=p1;
p1->f0=p2;
p2->f0=p3;
p3->f0=p4;
p4->f0=p5;
p5->f0=p6;
p6->f0=x;
}
void stress_scc_9(){
auto x=std::make_shared<S>();
auto p1=std::make_shared<S>();
auto p2=std::make_shared<S>();
auto p3=std::make_shared<S>();
auto p4=std::make_shared<S>();
auto p5=std::make_shared<S>();
auto p6=std::make_shared<S>();
auto p7=std::make_shared<S>();
auto p8=std::make_shared<S>();
x->f0=p1;
p1->f0=p2;
p2->f0=p3;
p3->f0=p4;
p4->f0=p5;
p5->f0=p6;
p6->f0=p7;
p7->f0=p8;
p8->f0=x;
}
void stress_scc_12(){
auto x=std::make_shared<S>();
auto p1=std::make_shared<S>();
auto p2=std::make_shared<S>();
auto p3=std::make_shared<S>();
auto p4=std::make_shared<S>();
auto p5=std::make_shared<S>();
auto p6=std::make_shared<S>();
auto p7=std::make_shared<S>();
auto p8=std::make_shared<S>();
auto p9=std::make_shared<S>();
auto p10=std::make_shared<S>();
auto p11=std::make_shared<S>();
x->f0=p1;
p1->f0=p2;
p2->f0=p3;
p3->f0=p4;
p4->f0=p5;
p5->f0=p6;
p6->f0=p7;
p7->f0=p8;
p8->f0=p9;
p9->f0=p10;
p10->f0=p11;
p11->f0=x;
}
void stress_fields_1(){
auto x=std::make_shared<S>();
x->f0=x;
}
void stress_fields_2(){
auto x=std::make_shared<S>();
x->f0=x;
x->f1=x;
}
void stress_fields_3(){
auto x=std::make_shared<S>();
x->f0=x;
x->f1=x;
x->f2=x;
}
void stress_fields_4(){
auto x=std::make_shared<S>();
x->f0=x;
x->f1=x;
x->f2=x;
x->f3=x;
}
void stress_fields_5(){
auto x=std::make_shared<S>();
x->f0=x;
x->f1=x;
x->f2=x;
x->f3=x;
x->f4=x;
}
void stress_fields_6(){
auto x=std::make_shared<S>();
x->f0=x;
x->f1=x;
x->f2=x;
x->f3=x;
x->f4=x;
x->f5=x;
}