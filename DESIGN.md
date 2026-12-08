# Design notes

You record a bhop run, fly around it in noclip and drag points on its route. The editor
changes the run's inputs so it actually goes there. What comes out is still a normal input
recording. Bhop first, surf later.

A run is a start state plus one input per tick (view angles, forward/side, buttons).
Positions always come from simulating those inputs, never from the recording, so an edit
can't make a route the game won't play.

The simulation uses the game's own movement code. The client has the same CS:S movement
code as the server for prediction (IGameMovement, "GameMovement001" in client.dll), and the
editor calls it directly instead of rewriting it. Being one float off desyncs a run, so it
has to be exact.

Re-simulating a whole run is cheap (a few ms per thousand ticks). Searching for new inputs
isn't, so an edit only re-solves a window of ticks around the node, and the window has to
end up back on the original run (same position, velocity, ground state).

Some things only the server knows: map triggers (teleports, boosters, gravity) and plugin
rules. On a shavit server the editor needs two rules the client's movement code doesn't
have: runspeed as the speed cap (the client caps at its weapon's 250) and stamina reset to
0 every tick (easybhop). The server plugin will report these and check finished edits.

## Progress

1. Sim probe - done. The 64-bit client's CMoveData follows the SDK layout (buttons +0x24,
   forward/side/up +0x2C/+0x34/+0x38, velocity +0x44, origin +0x9C, ends at +0xA8).
   ProcessMovement is vtable slot 1 and only writes a few dozen player fields.
2. Sim check - done. Replaying only the inputs from one server state matched all 2480
   following server updates of a bhop recording exactly, with the two shavit rules above.
3. Timeline viewer - done, first version. A recording opens as a run (server start state
   plus inputs), gets simulated with the server rules and drawn: route, jump and landing
   nodes, ghost box, slider and playback.
4. First edit - move one landing spot, re-solve the yaw for that jump.
5. Limits - show where a node can actually go and stop the drag there.
6. Bigger edits - several jumps at once, jump timing, "make this part faster".
7. Triggers and surf.
