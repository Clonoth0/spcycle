#include <memory>
struct Task;
#ifdef WEAK_CACHE
using Cache=std::weak_ptr<Task>;
#define READ(p) ((p).lock())
#else
using Cache=std::shared_ptr<Task>;
#define READ(p) (p)
#endif
#ifdef NATIVE
#include <iostream>
int destroyed=0;
#endif
struct Task {
    Cache cached;
    std::shared_ptr<Task> back;
#ifdef NATIVE
    ~Task() { ++destroyed; }
#endif
};
void commit(int& count) { count=1; }
int guarded_commit(bool keep) {
    int written=0;
    auto holder=std::make_shared<Task>();
    auto target=std::make_shared<Task>();
    if (keep) {
        holder->cached=target;
        target->back=holder;
        target.reset();
        auto job=READ(holder->cached);
        if (job) commit(written);
    } else {
        commit(written);
    }
    return written;
}
int exclusive(bool keep) {
    auto a=std::make_shared<Task>();
    auto b=std::make_shared<Task>();
    if (keep) a->cached=b;
    if (!keep) b->back=a;
    return 0;
}
#ifdef NATIVE
int main(int argc,char** argv) {
    if (argc!=3) return 2;
    bool keep=argv[2][0]=='1';
    int result=argv[1][0]=='e'?exclusive(keep):guarded_commit(keep);
    std::cout<<result<<" "<<destroyed<<"\n";
}
#endif
