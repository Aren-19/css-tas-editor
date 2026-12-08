==============
CSS TAS Editor
==============

A timeline editor for Counter-Strike: Source bhop runs, built on `MMR1R <https://github.com/Aren-19/css-mmr>`__. Record a run, fly around it in noclip, grab a node on its route, move it, and the editor rewrites the run's inputs so it really goes there. The result is a normal input recording that replays exactly.

Early development. See `DESIGN.md <DESIGN.md>`__ for the plan and where it's at.

Use it the same way as MMR1R: on your own server, with ``-insecure``, injected into ``cstrike_win64.exe``. Inject either this or MMR1R, not both. It reads the same run library (``%LOCALAPPDATA%\MMR1\library``), so runs recorded with MMR1R open here.

Building needs Visual Studio 2026 with the C++ desktop workload:

.. code:: bash

    msbuild css-tas-editor.slnx /p:Configuration=Release /p:Platform=x64

Includes `Dear ImGui <https://github.com/ocornut/imgui>`__ (MIT) and `MinHook <https://github.com/TsudaKageyu/minhook>`__ (BSD 2-Clause); see `THIRD_PARTY_NOTICES.txt <THIRD_PARTY_NOTICES.txt>`__.
