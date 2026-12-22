# No Clothes technical notes

Detailed scope and implementation notes for the **No Clothes** option. Player-facing usage is in the README.

## Covered models

- Title and main menu scene models
- Base.cpk character-select models (`title/*setting.apk`): Catherine, Katherine, Rin, Johnny, Orlando, Toby, Erica,
  Thomas Mutton and Joker
- Patch.cpk puzzle models (`patch/character/puzzle/c02_30.gfs`, `c02_31.gfs`, `c03_30.gfs`, `c04_30.gfs`,
  `c05_30.gfs`, `c06_30.gfs`, `c07_30.gfs`, `c08_30.gfs`, `c09_30.gfs`, `c19_30.gfs` and `c20_30.gfs`):
  Vincent, Catherine, Katherine, Johnny, Orlando, Toby, Erica, Thomas Mutton, Joker and Rin
- Patch.cpk `patch/character/eroglass/c02_40.gfs`, `c03_40.gfs`, `c04_40.gfs`, `c05_40.gfs`, `c06_40.gfs`,
  `c07_40.gfs`, `c07_44.gfs`, `c08_40.gfs`, `c09_40.gfs`, `c09_41.gfs`, `c09_42.gfs` and `c20_40.gfs` base bodies
  (Vincent, Catherine, Katherine, Johnny, Orlando, Toby, Erica, Thomas Mutton and Rin) when scenes load the
  eroglass paths
- Vincent's character-select models (`title/c02_characterselect_*.GMD`) and special cutscene model (`c02_11.gfs`)
- Main characters' story GFS models (`character/02/c02_*.gfs` through `character/09/c09_*.gfs`, `character/12/c12_*.gfs`
  and `character/20/c20_*.gfs`), patched in place so their skeletons, animations, faces, hair and scene props stay
  intact (for example the bar props in `c04_10.gfs`, the drinks and food in `c06_00.gfs`, and the stage props in
  `c09_00.gfs`/`c09_01.gfs`)
- Event-shot models `character/02/c02_00_*.gmd` (Vincent's shirtless bar model) and `character/20/c20_02_*.gmd`
  (Rin's sailor outfit in events), patched in place like their GFS counterparts
- Vincent's `c02_00` shirtless model (boxer overlays hidden, body texture cleaned and genital mesh added) and the
  static `c02_10` bar-counter model (clothed body replaced by the clean nude source body while its props stay intact)
- Base.cpk loading-screen model `title/ld002_00.GMD`: the boxer geometry inside the posed body mesh and its lining
  (`body_ura`) are removed and Vincent's genital mesh is added, keeping the skeleton, face, hair, pillow and motion
  intact
- Base.cpk cellphone photo (`cellphone/*cellphone.apk` → `cellphone/keitai_image003.dds`), Model.cpk 3D event
  phone prop (`character/99/c99_42_0001.GMD` → `gazo.dds`) and Rin's event phone video (`data/movie2/mov332.usm` in
  `e350/020`): replaces Catherine's phone photo with the black lace lingerie variant in both the 3D cutscene prop
  (`e018/010`) and the localized cellphone APKs, and renders Rin's retargeted 3D nude body (`c03_03.gfs` on `c20_00.GFS`
  animated by `c20_00_35020.GAP` Clip 3) into `mov332.usm` at Videodec2 decode time so the phone video matches her nude
  scene model

Not covered: other event-specific GMD models (for example `c100_*.gmd` and `c99_*.gmd` props/scenes), the Patch.cpk
eroglass background NPC/prop models (`c30_40` through `c100_48`), other background NPCs, and the pre-rendered movies in
`data/movie`/`movie2` (video, not 3D models). Story cinematics in `Base.cpk` are `event/eNNN/SSS` scenes; those using
character GFS/GMD models show the same replacements, while other event-specific GMD props are unchanged. Changes apply
when a model is loaded, not to a model already on screen.

All supported game builds are covered: CUSA14836 1.00 (USA), CUSA15036 1.00 (Europe) and CUSA15036 1.01 (Europe
update/backport). They share the same executable family and game archives, so the runtime patches and model overlays
apply identically on Windows and Linux. The built-in DLC content uses the same archives and receives the same model
replacements when enabled.

## Body replacement

The title women (Catherine, Katherine and Rin), Trisha (Luu), Erica, Thomas Mutton, Joker and the story models of
Johnny, Orlando and Toby use complete nude 3D bodies built from the game's body meshes. They keep their skeletons,
animations, hair, faces, glasses, nails, tongues, jewelry and body chains; Trisha's clothes and jewelry are hidden
instead. Her body is the c03 nude body (omitting c03's tongue mesh `skin_body_bMt` so she keeps her own animated tongue `face_1:1`) scaled to the bounds of her original `hada`, `momo` and `kutu` body parts (or
`kutu_out` on the hair-down model when no separate `kutu` mesh is present), with her chest fitted back inside her original torso envelope (and recessed behind her front hair on `c12_01`); her dress, trim outlines (`gold_out`,
`nek_res_out`), gold ornaments, necklace and rings (`gold_1`, `gold_1:1`, `nek_res`, `yubi_wa`) are hidden; her neck
blends the original `hada` neck skin weights onto the scaled body so it follows the head rig, and her skin tone
matches her face. Skin textures are cleaned
and nipples, vulva and gluteal cleft are painted where applicable. Vincent's nude models remove boxers and painted
underwear and add a small flaccid genital mesh; his loading-screen model drops the boxer islands from its posed body
mesh, hides the boxer lining and adds the same genital mesh. His story, static and shirtless models also clear the
baked toon
shadow map on the body and copy the source skin material's shading attributes, so the nude skin keeps its colour in
dim scenes.

Model replacement builds retargeted meshes from the source body palettes onto the target character skeleton, using
bone-index maps and optional source anchors for forearm twists and toes, plus a neck warp to match the original neck
skin weights where the target rig needs it. Katherine's `c04_00`, title, puzzle and eroglass models fit the retargeted body's upper neck ring directly onto the
target body's original `Bip01 Head` seam ring (ignoring the lower clothed collar), leaving her face and jawline meshes
untouched while closing the throat and nape gap 360 degrees around. Her retargeted body neck weights are also pulled
toward the head bone in the upper neck (handling both Z-up and Y-up models), so the throat skin tilts with the head
instead of opening a transparent gap around the neck in posed scenes.
Katherine's `c04_10` story model fits the neck on the target opening's vertical axis and appends a body-space
`Bip01 Head` palette entry, derived from the face bind entries and the body neck entry, so its upper neck follows the
head without using another mesh's bind space. Orlando's story models instead align
the retargeted neck center and height smoothly to the original neck envelope, because the original collar helper bones
have sparse slice bounds that fold the retargeted neck.
Vincent's own story models and Thomas Mutton's story, select, puzzle and eroglass
models skip the neck warp because their suited originals' neck bounds include the shirt collar, which shifts and widens
the retargeted neck off the head; their retargeted neck keeps the target model's original neck skin weights where the
shared skin vertices coincide, so the neck follows the head rig. Johnny's story and puzzle models warp the retargeted
neck to his hidden `body hada` skin mesh instead of his suit body, whose collar bounds fold the neck; Toby's story and
puzzle models warp only the upper neck smoothly to the complete upper cylinder of his original neck (leaving his
retargeted shoulders, clavicles and upper back watertight, since his uniform collar covers the lower back of the
original neck). Vincent's `kC02ToC02StoryMap` story bodies instead
retarget every vertex through the shared `Bip01 Spine2` bind frame, keeping the nude body's neck and shoulder surface
intact instead of shifting it by the suit skeleton's helper rest offsets. `c02_08` and `c02_45` use
`kC02ToC02Story95HandsMap` for their swapped hand/elbow helper and right-hand finger bone order so the retargeted hands
follow the hand bones that move scene props; Mutton's retargeted neck takes the nearest
original neck weights because his collar geometry differs from the nude neck. All of Mutton's story (`c09_00`, `c09_01`,
`c09_02`), eroglass (`c09_40`, `c09_41`, `c09_42`), select and puzzle models use the complete retargeted `c02` nude body
with a broadened torso, an upper neck ring welded onto his `Material #345_4` face seam in `Bip01 Neck` local space
(matching its `Bip01 Neck` skin weights and seam normals), his `ring` mesh (which includes the metallic neck clasp on
story and puzzle models) hidden, his own texture names and face-matching skin shading attributes preserved in place so
they do not collide with Vincent's body texture in shared scenes, and the tone curve matched to his face seam. Story models are patched in place: only
the body mesh and its material textures change, the clothing and outline meshes are hidden, and the skeleton,
animations, face, hair, accessories and scene props are preserved. Erica's food-order pad and pen props
(`body_obj` in `c08_00.gfs` and `c08_40.gfs`, the matching `body`/`body:1` meshes in `c08_02.gfs`/`c08_03.gfs` and the
character-select model) are hidden with her waitress outfit so the order pad does not stay floating when the body is
replaced. Erica and Rin's character-select models use the shared retargeting path instead of bounding-box scaling.
Shared target
bone groups pick a single source anchor with matching transform sign; no mirroring of the source axes is applied.
Normals use the cofactor of the blended linear map, and the neck warp and forearm scaling recompute vertex normals from
the deformed mesh. Retargeting also corrects mirrored helper bones whose local frame has the opposite handedness on
the source and target rigs, choosing the axis flip closest to the bind pose so those skin patches are not reflected
inside out. Erica's c08 rigs roll the left breast helper bone 180 degrees around its local X axis, so its retarget
transform is aligned to `Bip01 Spine2` and the left breast matches the right on her select, story, puzzle and eroglass
bodies. Erica's retargeted upper arms are widened with a shoulder-to-elbow taper (1.90 select, 1.65 story) to match
the original c08 body thickness; Rin's select and story bodies keep the source retargeted arm proportions and normals
(the arm widening and normal recomputation are skipped) and the arm twist weights of the retargeted select bodies map
to the target twist bones. Rin's select and story bodies anchor the
upper-arm twist bones to the main upper arm, anchor the toe bones to the c03 ball-of-foot bones (17/48), scale the
source calf bones to Rin's shorter shin length so the ankles and insteps do not fold, align the c03 torso bone
rotations with the target spine and clean the
retargeted torso weights (arm twist, clavicle and upper-arm influences are moved off the chest surface and the spine
weights fade smoothly across the torso height) so the c03 breast apex no longer separates from the chest when
animations bend or twist Rin's spine or arms. Catherine's and Katherine's title, select and
puzzle feet keep their weights on the calf so the bare feet do not follow the heeled shoe animation; Katherine's
title, select, puzzle, eroglass and story models use the c03 nude body retargeted onto her skeletons instead of the
c04_40 mesh, whose high-heel geometry is replaced. Rin's character-select feet use the same calf mapping. Rin's select
and event skins are tinted to match her face tone and use
the source body shadow map instead of a flat white shadow. Rin's event/story models (`c20_00.gfs`, `c20_01.gfs`, `c20_02.gfs`,
`c20_03.gfs`, `c20_10.gfs` and the `c20_02_*.gmd` shot files) are patched in place on their own skeletons while the
cage, bottle, hair, face and other scene props stay intact and the clothing and outline meshes are hidden. The
Patch.cpk eroglass base bodies are overlaid the same way on their own skeletons; Catherine's eroglass body keeps her
face, hair, phone and props while the bra and body outline are hidden; Katherine's eroglass body keeps her face,
hair, glasses and props.
