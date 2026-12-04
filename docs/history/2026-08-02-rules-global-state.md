# Rules module state was global

- **Date:** 2026-08-02
- **Component:** network (rules module)
- **Found by:** design review

## Problem
A node could not serve two zones without mixing them, there was nothing identifiable to reassign to another node, and the state died at library unload without order.

## Cause
Module state in global variables.

## Fix
All authoritative state hangs from a per-zone object.

## Where
`src/Haruka/Network/DefaultRules.cpp`
