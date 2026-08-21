# Experimentation

When a hypothesis is tested and does not resolve the reported issue, revert its
code changes before starting the next hypothesis. Keep one isolated change per
A/B test so results remain deterministic.

When a tested snapshot resolves a problem or establishes a stable baseline,
commit its source, documentation, and reproducible firmware artifact promptly.
