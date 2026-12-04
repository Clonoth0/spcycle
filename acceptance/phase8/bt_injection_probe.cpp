#include <behaviortree_cpp/blackboard.h>
#include <iostream>
#include <string>
using Board=BT::Blackboard;

// Return 1 iff the last legitimate owner was released at the declared boundary.
int cycle_release() {
    auto parent=Board::create();
    auto child=Board::create(parent);
    std::weak_ptr<Board> observed=parent;
    parent->set("child",child);
    child.reset();
    parent.reset();
    bool freed=observed.expired();
    if(auto retained=observed.lock()) retained->unset("child");
    return freed;
}
int navigation_release() {
    auto parent=Board::create();
    auto child=Board::create(parent);
    std::weak_ptr<Board> observed=parent;
    {auto nav=child->parent(); if(nav!=parent) return -1;}
    parent.reset();
    return observed.expired();
}
int root_release() {
    auto parent=Board::create();
    auto middle=Board::create(parent);
    auto child=Board::create(middle);
    std::weak_ptr<Board> observed=middle;
    if(child->rootBlackboard()!=parent.get()) return -1;
    middle.reset();
    return observed.expired();
}
int lookup_release() {
    auto b=Board::create(); b->set("key",17);
    std::weak_ptr<Board::Entry> observed=b->getEntry("key");
    b->unset("key");
    return observed.expired();
}
int locked_release() {
    auto b=Board::create(); b->set("work",23);
    std::weak_ptr<Board::Entry> observed=b->getEntry("work");
    {auto value=b->getAnyLocked("work"); if(!value) return -1;}
    b.reset();
    return observed.expired();
}
int creation_release() {
    auto b=Board::create(); b->set("new",31);
    std::weak_ptr<Board::Entry> observed=b->getEntry("new");
    b.reset();
    return observed.expired();
}
int main(int argc,char** argv) {
    if(argc!=2) return 2;
    std::string id=argv[1]; int r;
    if(id=="cycle_release") r=cycle_release();
    else if(id=="navigation_release") r=navigation_release();
    else if(id=="root_release") r=root_release();
    else if(id=="lookup_release") r=lookup_release();
    else if(id=="locked_release") r=locked_release();
    else if(id=="creation_release") r=creation_release();
    else return 3;
    std::cout<<r<<"\n"; return r<0;
}
