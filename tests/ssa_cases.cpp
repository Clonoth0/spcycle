#include <climits>
#include <memory>

struct Cell { std::shared_ptr<Cell> next; };
#ifdef SPCYCLE_REPLAY
static std::weak_ptr<Cell> probe;
#define OBSERVE(p) probe = p
#else
#define OBSERVE(p)
#endif

int step(int x) {
    if (x < 4) return x + 2;
    return x - 1;
}

void attach_if_four(std::shared_ptr<Cell> p, int x) {
    if (x == 4) p->next = p;
}

void propagated(int n) {
    auto p = std::make_shared<Cell>();
    OBSERVE(p);
    if (n < 0 || n > 4) return;
    int v = n;
    ++v;
    attach_if_four(p, v + 1);
    if (n != 2) p->next.reset();
}

void separate_returns(int n) {
    auto p = std::make_shared<Cell>();
    OBSERVE(p);
    if (n < 0 || n > 4) return;
    int first = step(n + 1);
    int second = step(n);
    if (first == 3 && second == 4) p->next = p;
}

void return_witness(int n) {
    auto p = std::make_shared<Cell>();
    OBSERVE(p);
    if (n < 0 || n > 4) return;
    int first = step(n + 1);
    n += 1;
    n = step(first);
    --n;
    if (first == 5 && n == 3) p->next = p;
}

int recursive_value(int n) {
    if (n == 0) return 2;
    int child = recursive_value(n - 1);
    return child + 1;
}

void recursive_witness(int n) {
    auto p = std::make_shared<Cell>();
    OBSERVE(p);
    if (n < 0 || n > 4) return;
    int result = recursive_value(n);
    if (result == 5) p->next = p;
}

void overflow_only(int n) {
    auto p = std::make_shared<Cell>();
    OBSERVE(p);
    if (n != INT_MAX) return;
    int x = n;
    x++;
    if (x < n) p->next = p;
}

void guarded_add(int n) {
    auto p = std::make_shared<Cell>();
    OBSERVE(p);
    if (n == INT_MAX) return;
    int x = n + 1;
    if (x < n) p->next = p;
}

void mixed_square(int n) {
    auto p = std::make_shared<Cell>();
    OBSERVE(p);
    int x = n * n;
    if (x == 4) p->next = p;
}

void subtraction(int n) {
    if (n != INT_MIN) return;
    n -= 1;
}
void negation(int n) {
    if (n != INT_MIN) return;
    n = -n;
}
void division(int n) {
    if (n != INT_MIN) return;
    n /= -1;
}
void zero_divisor(int n) {
    if (n == 0) n = 1 % n;
}
void invalid_shift(int n) {
    if (n == 32) n = 1 << n;
}
void guarded_division(int n) {
    auto p = std::make_shared<Cell>();
    OBSERVE(p);
    if (n != 0 && 10 / n == 5) p->next = p;
}
void modulo_cast(int n) {
    auto p = std::make_shared<Cell>();
    OBSERVE(p);
    unsigned u = static_cast<unsigned>(n);
    u += 1u;
    unsigned char small = static_cast<unsigned char>(u);
    if (n == -1 && (small | 2) == 2) p->next = p;
}

void bump_alias(int& a, int& b) {
    a += 1;
    b += 2;
}

void alias_witness(int n) {
    auto p = std::make_shared<Cell>();
    OBSERVE(p);
    if (n < 0 || n > 4) return;
    int& alias = n;
    bump_alias(alias,n);
    if (n == 5) p->next = p;
}

void short_call(int n) {
    auto p = std::make_shared<Cell>();
    OBSERVE(p);
    if (n == 2 && step(n) == 4) p->next = p;
}

bool positive(int n) { return n > 0; }
void loop_updates(int n) {
    auto p = std::make_shared<Cell>();
    OBSERVE(p);
    if (n < 0 || n > 4) return;
    int count = 0;
    while (positive(n)) {
        int old = n--;
        count += old;
    }
    if (count == 6 && n == 0) p->next = p;
}
