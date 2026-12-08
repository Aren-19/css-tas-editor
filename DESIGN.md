# CSS TAS Editor: design

A timeline editor for Counter-Strike: Source bhop runs. You record a run with the recorder (inherited from MMR1R), then fly around it in noclip. The run is shown in the world as a route with nodes you can grab and move. When you move a node, the editor rewrites the run's inputs so the new route is exactly what the game produces. The result is still a plain input file that replays like any other recording.

Bhop comes first. Surf comes later.

## Principles

1. **Inputs are the truth.** A run is a start state plus one input per tick: view angles, forward and side movement, and buttons. Positions are only ever derived from inputs by simulating them. An edit can never produce a route the game won't play. The worst case is "can't reach that spot".
2. **Simulate with the game's own movement code.** CS:S movement isn't public source, and a one-float mismatch desyncs a run. The client already contains the exact CS:S movement code: it predicts your movement with it, behind `IGameMovement` ("GameMovement001" in client.dll). The editor calls it instead of re-implementing it.
3. **Solve locally.** Re-simulating a whole 10k-tick run takes milliseconds. Searching for inputs is what's expensive. An edit only re-solves a window of ticks around the node. The window has to rejoin the original run at its end: same position, velocity and ground state. Otherwise everything after it is re-simulated and shown as diverged from that tick on.
4. **The server confirms the result.** The client sim covers movement and world collision. The server plugin covers what the client can't know: map triggers such as boosters, teleports and gravity changes, and server-only settings like shavit's runspeed. It also replays a finished edit to confirm it matches tick for tick.

## Pieces

| Piece | Where | Job |
|---|---|---|
| Recorder, run files, hooks, ImGui, world drawing | client DLL (from MMR1R) | record and replay, draw route, nodes and gizmos |
| Simulator | client DLL | `state + input -> next state`, via the client's IGameMovement, with the player entity's movement fields saved and restored around each call |
| Node view | client DLL | splits the route into nodes: every jump, every landing, every N ticks |
| Solver | client DLL | turns "go through here" (plus rejoin) into inputs for the window: per-tick yaw, keys and jump timing |
| Reachable volume | client DLL | samples inputs from the node before to show where a node can physically go; the drag stops at its edge |
| Ghost and checks | server plugin | ghost player at the scrubbed tick; trigger handling; full replay check of an edit |

## Milestones

1. **Sim probe** (done): measure the 64-bit client's IGameMovement, the move data layout, and which player fields movement changes. Result: the interface and CMoveData match the SDK order (ProcessMovement is vtable slot 1; buttons +0x24, forward/side/up +0x2C/+0x34/+0x38, velocity +0x44, origin +0x9C, end +0xA8), and movement writes only a few dozen player fields (ground entity, flags, duck and jump timers, fall velocity, punch angle, stamina, collision bounds).
2. **Sim check** (done): re-simulate a recorded run from its start with the client's movement code, and match every recorded tick's position and velocity exactly. Result: replaying only the inputs from the first server state matched all 2480 later server updates of a bhop recording bit for bit. That needs two server rules the client's movement code doesn't know: shavit's runspeed as the speed cap (the client caps at its weapon's 250) and stamina reset to 0 every tick (shavit's easybhop). Map triggers (teleports, boosters) only run on the server; the check takes the server's state where one fires, the editor will get them from the plugin.
3. **Timeline viewer**: scrub through a run in noclip, with a ghost at the scrubbed tick and nodes at jumps and landings.
4. **First edit**: move one landing spot. The solver rewrites the yaw inputs of that air phase and rejoins at the next jump.
5. **Limits**: a reachable volume around the selected node, with drags clamped to it.
6. **Bigger edits**: multi-jump windows, jump timing changes, "make this section faster".
7. **Triggers and surf**: boosters, teleports and gravity triggers via the plugin, then ramps.
