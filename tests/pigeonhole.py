"""Pure Boolean timeout fixture shared by original and counterfactual SMT runs."""
import itertools


def balanced(parts, operator):
    while len(parts) > 1:
        parts = [f"({parts[i]} {operator} {parts[i+1]})" if i+1 < len(parts) else parts[i]
                 for i in range(0, len(parts), 2)]
    return parts[0]


def hard_guard():
    # Pigeonhole principle: 14 rows must each choose a column, but no two
    # rows can share any of the 13 columns. A single, pure Boolean query.
    slots = [[f"p{r}_{c}" for c in range(13)] for r in range(14)]
    clauses = [balanced(row, "||") for row in slots]
    for a, b in itertools.combinations(slots, 2):
        clauses.extend(f"(!{x} || !{y})" for x, y in zip(a, b))
    params = ", ".join("bool " + p for row in slots for p in row)
    return params, balanced(clauses, "&&")
