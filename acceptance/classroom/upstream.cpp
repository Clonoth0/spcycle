#include "node.h"
#ifdef WATCH
#include <cstdio>
#include <cstdlib>
#endif
void exercise() {
    auto root=std::make_shared<Node<int>>(1);
    auto leaf=std::make_shared<Node<int>>(2);
    root->addChild(leaf);
#ifdef WATCH
    std::weak_ptr<Node<int>> rp=root, lp=leaf;
#endif
    leaf.reset();
#ifdef WATCH
    if(root->getChildren().size()!=1 || root->getChildren()[0]->getParent()!=root) std::abort();
    std::printf("%d %d ",root->getChildren()[0]->getData(),!lp.expired());
    root.reset();
    std::printf("%d %d\n",!rp.expired(),!lp.expired());
#endif
}
int main(){ exercise(); }
