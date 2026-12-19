# IES relight: first before/after (untuned)

Worktree C:\Users\jacob\tlw_ies, branch claude/project-thread-1of6kn (switch work merged in: 3b5badffe).
Relight commit 14b2f6c86: 69 lights got their measured profiles (forest_relight_ies.py --count=chandelier:5 --flip=chandelier),
photometricScale 0.002, and the GI was re-baked (24 min).

The pairs are BEFORE on the left and AFTER on the right, from the same camera: living_room_mid, kitchen_dining_mid, upstairs_bathroom_mid,
ext_wallpack_s_pool, ext_porch_front, chandelier_side. The full shots are in C:\Users\jacob\tlw_ies\build\ies_review\{before,after,before_ext,after_ext}.

What I checked:
- The chandelier has 5 arms with upturned glass, so its candle-bulb profile is flipped (it was measured base-up, and these bulbs sit base-down).
  The bare bulb is kept as measured (base-up, the way it hangs).

What looks wrong at first glance (I've only looked closely at the living room so far):
- Living room: warmer, and a bit dimmer and flatter than before. The ceiling-disc pools don't read on the floor yet. Next step: try
  photometricScale around 0.003-0.004 or exposure, then re-check the ceilings (they should stay darkish).
- Not reviewed yet: the kitchen pendants, the vanity scallops, the wall-pack hot spot and scallops, the porch, leaks (--walls),
  banding, hard cutoffs.

Still to do:
- Retake the after shots with --walls.
- Measure perf before and after. The perf_before.txt in ies_review was taken on the switch tree without the IES code, so it isn't a fair "before".
- Use absolute out paths with house_shots.py: a relative path is resolved against the repo root.
