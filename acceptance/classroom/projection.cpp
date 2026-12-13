#include <memory>
// Projection of one addChild on a fresh root and a fresh child only.
struct TreeNode {
    std::shared_ptr<TreeNode> child;
    std::shared_ptr<TreeNode> parent;
};
void checkpoint() {}
void exercise() {
    auto root=std::make_shared<TreeNode>();
    auto leaf=std::make_shared<TreeNode>();
    leaf->parent=root;
    root->child=leaf;
    leaf.reset();
    checkpoint();
}
int main(){ exercise(); }
