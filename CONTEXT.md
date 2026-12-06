# Barricade

Barricade is a headless survival simulation: characters and threats act
in a built environment under deterministic, inspectable simulation rules.

## Language

### Environment

**Room**:
A contiguous interior space enclosed by a closed, non-self-intersecting
boundary: an ordered ring of vertices, concave permitted, where the wall
segment from the last vertex back to the first is implicit.
_Avoid_: area, zone, space, level

**Wall**:
One straight segment of a room's boundary between consecutive vertices,
including the implicit closing segment from the last vertex to the first.
_Avoid_: edge, side