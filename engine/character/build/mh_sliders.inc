/* Shape sliders on MakeHuman targets. Each end of a slider ("<id>+" at
 * its maximum, "<id>-" at its minimum) is one shape target, pre-summed at
 * build time from the rows below: the MakeHuman target (a path under
 * makehuman/data/targets, without ".target") times the factor. Paired
 * targets of the two sides ("l-..." and "r-...") are both listed.
 *
 * MHS(SP_*, side, "path", factor)
 *
 * Not here: presentation, age, muscle and fat are MakeHuman's macro axes
 * (gender, age, muscle, weight: the TK_MACRO corners); height is the
 * bake's uniform scale; chest_size is the breast macro's cup axis
 * (TK_ANATOMY_MACRO) and chest_shape its firmness axis. The rest have no
 * row here: posture turns the spine in the bake (posture_apply),
 * genital_size scales the genital part (parts_genital) and the face
 * variation sliders (midface_projection, face_breadth, feature_width) are
 * face_pca.c's. ear_point becomes the pointed ears part;
 * until then it uses MakeHuman's pointed ear shape. */

/* body */
MHS(SP_frame, 1, "torso/torso-scale-horiz-incr", 0.5f)
MHS(SP_frame, 1, "hip/hip-scale-horiz-incr", 0.5f)
MHS(SP_frame, -1, "torso/torso-scale-horiz-decr", 0.5f)
MHS(SP_frame, -1, "hip/hip-scale-horiz-decr", 0.5f)

/* proportions */
MHS(SP_shoulder_width, 1, "measure/measure-shoulder-dist-incr", 1.0f)
MHS(SP_shoulder_width, -1, "measure/measure-shoulder-dist-decr", 1.0f)
MHS(SP_chest_width, 1, "measure/measure-underbust-circ-incr", 1.0f)
MHS(SP_chest_width, -1, "measure/measure-underbust-circ-decr", 1.0f)
MHS(SP_waist_width, 1, "measure/measure-waist-circ-incr", 1.0f)
MHS(SP_waist_width, -1, "measure/measure-waist-circ-decr", 1.0f)
MHS(SP_hip_width, 1, "hip/hip-scale-horiz-incr", 1.0f)
MHS(SP_hip_width, -1, "hip/hip-scale-horiz-decr", 1.0f)
MHS(SP_torso_length, 1, "torso/torso-scale-vert-incr", 1.0f)
MHS(SP_torso_length, -1, "torso/torso-scale-vert-decr", 1.0f)
MHS(SP_leg_length, 1, "armslegs/upperlegs-height-incr", 1.0f)
MHS(SP_leg_length, 1, "armslegs/lowerlegs-height-incr", 1.0f)
MHS(SP_leg_length, -1, "armslegs/upperlegs-height-decr", 1.0f)
MHS(SP_leg_length, -1, "armslegs/lowerlegs-height-decr", 1.0f)
MHS(SP_arm_length, 1, "measure/measure-upperarm-length-incr", 1.0f)
MHS(SP_arm_length, 1, "measure/measure-lowerarm-length-incr", 1.0f)
MHS(SP_arm_length, -1, "measure/measure-upperarm-length-decr", 1.0f)
MHS(SP_arm_length, -1, "measure/measure-lowerarm-length-decr", 1.0f)
MHS(SP_neck_length, 1, "neck/neck-scale-vert-incr", 1.0f)
MHS(SP_neck_length, -1, "neck/neck-scale-vert-decr", 1.0f)
MHS(SP_neck_width, 1, "measure/measure-neck-circ-incr", 1.0f)
MHS(SP_neck_width, -1, "measure/measure-neck-circ-decr", 1.0f)
MHS(SP_head_size, 1, "head/head-scale-horiz-incr", 1.0f)
MHS(SP_head_size, 1, "head/head-scale-vert-incr", 1.0f)
MHS(SP_head_size, 1, "head/head-scale-depth-incr", 1.0f)
MHS(SP_head_size, -1, "head/head-scale-horiz-decr", 1.0f)
MHS(SP_head_size, -1, "head/head-scale-vert-decr", 1.0f)
MHS(SP_head_size, -1, "head/head-scale-depth-decr", 1.0f)
MHS(SP_hand_size, 1, "armslegs/l-hand-scale-incr", 1.0f)
MHS(SP_hand_size, 1, "armslegs/r-hand-scale-incr", 1.0f)
MHS(SP_hand_size, -1, "armslegs/l-hand-scale-decr", 1.0f)
MHS(SP_hand_size, -1, "armslegs/r-hand-scale-decr", 1.0f)
MHS(SP_foot_size, 1, "armslegs/l-foot-scale-incr", 1.0f)
MHS(SP_foot_size, 1, "armslegs/r-foot-scale-incr", 1.0f)
MHS(SP_foot_size, -1, "armslegs/l-foot-scale-decr", 1.0f)
MHS(SP_foot_size, -1, "armslegs/r-foot-scale-decr", 1.0f)

/* fat */
MHS(SP_fat_abdomen, 1, "stomach/stomach-tone-decr", 1.0f)
MHS(SP_fat_abdomen, -1, "stomach/stomach-tone-incr", 1.0f)
MHS(SP_fat_hips, 1, "buttocks/buttocks-volume-incr", 1.0f)
MHS(SP_fat_hips, -1, "buttocks/buttocks-volume-decr", 1.0f)
MHS(SP_fat_thighs, 1, "armslegs/l-upperleg-fat-incr", 1.0f)
MHS(SP_fat_thighs, 1, "armslegs/r-upperleg-fat-incr", 1.0f)
MHS(SP_fat_thighs, -1, "armslegs/l-upperleg-fat-decr", 1.0f)
MHS(SP_fat_thighs, -1, "armslegs/r-upperleg-fat-decr", 1.0f)
MHS(SP_fat_arms, 1, "armslegs/l-upperarm-fat-incr", 1.0f)
MHS(SP_fat_arms, 1, "armslegs/r-upperarm-fat-incr", 1.0f)
MHS(SP_fat_arms, -1, "armslegs/l-upperarm-fat-decr", 1.0f)
MHS(SP_fat_arms, -1, "armslegs/r-upperarm-fat-decr", 1.0f)
MHS(SP_fat_face, 1, "head/head-fat-incr", 1.0f)
MHS(SP_fat_face, -1, "head/head-fat-decr", 1.0f)

/* face */
MHS(SP_face_width, 1, "head/head-scale-horiz-incr", 1.0f)
MHS(SP_face_width, -1, "head/head-scale-horiz-decr", 1.0f)
MHS(SP_face_length, 1, "head/head-scale-vert-incr", 1.0f)
MHS(SP_face_length, -1, "head/head-scale-vert-decr", 1.0f)

/* eyes (corner1 is the outer corner, corner2 the inner) */
MHS(SP_eye_size, 1, "eyes/l-eye-scale-incr", 1.0f)
MHS(SP_eye_size, 1, "eyes/r-eye-scale-incr", 1.0f)
MHS(SP_eye_size, -1, "eyes/l-eye-scale-decr", 1.0f)
MHS(SP_eye_size, -1, "eyes/r-eye-scale-decr", 1.0f)
MHS(SP_eye_spacing, 1, "eyes/l-eye-trans-out", 1.0f)
MHS(SP_eye_spacing, 1, "eyes/r-eye-trans-out", 1.0f)
MHS(SP_eye_spacing, -1, "eyes/l-eye-trans-in", 1.0f)
MHS(SP_eye_spacing, -1, "eyes/r-eye-trans-in", 1.0f)
MHS(SP_eye_height, 1, "eyes/l-eye-trans-up", 1.0f)
MHS(SP_eye_height, 1, "eyes/r-eye-trans-up", 1.0f)
MHS(SP_eye_height, -1, "eyes/l-eye-trans-down", 1.0f)
MHS(SP_eye_height, -1, "eyes/r-eye-trans-down", 1.0f)
MHS(SP_eye_tilt, 1, "eyes/l-eye-corner1-up", 1.0f)
MHS(SP_eye_tilt, 1, "eyes/r-eye-corner1-up", 1.0f)
MHS(SP_eye_tilt, -1, "eyes/l-eye-corner1-down", 1.0f)
MHS(SP_eye_tilt, -1, "eyes/r-eye-corner1-down", 1.0f)
MHS(SP_eyelid, 1, "eyes/l-eye-eyefold-concave", 1.0f)
MHS(SP_eyelid, 1, "eyes/r-eye-eyefold-concave", 1.0f)
MHS(SP_eyelid, -1, "eyes/l-eye-eyefold-convex", 1.0f)
MHS(SP_eyelid, -1, "eyes/r-eye-eyefold-convex", 1.0f)

/* brows */
MHS(SP_brow_height, 1, "eyebrows/eyebrows-trans-up", 1.0f)
MHS(SP_brow_height, -1, "eyebrows/eyebrows-trans-down", 1.0f)
MHS(SP_brow_ridge, 1, "eyebrows/eyebrows-trans-forward", 1.0f)
MHS(SP_brow_ridge, -1, "eyebrows/eyebrows-trans-backward", 1.0f)

/* nose */
MHS(SP_nose_width, 1, "nose/nose-scale-horiz-incr", 1.0f)
MHS(SP_nose_width, -1, "nose/nose-scale-horiz-decr", 1.0f)
MHS(SP_nose_length, 1, "nose/nose-scale-vert-incr", 1.0f)
MHS(SP_nose_length, -1, "nose/nose-scale-vert-decr", 1.0f)
MHS(SP_nose_bridge, 1, "nose/nose-greek-incr", 1.0f)
MHS(SP_nose_bridge, -1, "nose/nose-greek-decr", 1.0f)
MHS(SP_nose_tip, 1, "nose/nose-point-up", 1.0f)
MHS(SP_nose_tip, -1, "nose/nose-point-down", 1.0f)

/* mouth */
MHS(SP_mouth_width, 1, "mouth/mouth-scale-horiz-incr", 1.0f)
MHS(SP_mouth_width, -1, "mouth/mouth-scale-horiz-decr", 1.0f)
MHS(SP_lip_upper, 1, "mouth/mouth-upperlip-volume-incr", 1.0f)
MHS(SP_lip_upper, -1, "mouth/mouth-upperlip-volume-decr", 1.0f)
MHS(SP_lip_lower, 1, "mouth/mouth-lowerlip-volume-incr", 1.0f)
MHS(SP_lip_lower, -1, "mouth/mouth-lowerlip-volume-decr", 1.0f)
MHS(SP_mouth_height, 1, "mouth/mouth-trans-up", 1.0f)
MHS(SP_mouth_height, -1, "mouth/mouth-trans-down", 1.0f)

/* ears */
MHS(SP_ear_size, 1, "ears/l-ear-scale-incr", 1.0f)
MHS(SP_ear_size, 1, "ears/r-ear-scale-incr", 1.0f)
MHS(SP_ear_size, -1, "ears/l-ear-scale-decr", 1.0f)
MHS(SP_ear_size, -1, "ears/r-ear-scale-decr", 1.0f)
MHS(SP_ear_angle, 1, "ears/l-ear-wing-incr", 1.0f)
MHS(SP_ear_angle, 1, "ears/r-ear-wing-incr", 1.0f)
MHS(SP_ear_angle, -1, "ears/l-ear-wing-decr", 1.0f)
MHS(SP_ear_angle, -1, "ears/r-ear-wing-decr", 1.0f)
MHS(SP_ear_point, 1, "ears/l-ear-shape-pointed", 1.0f)
MHS(SP_ear_point, 1, "ears/r-ear-shape-pointed", 1.0f)

/* jaw (head-square widens the jaw's angles; the inverted triangle narrows
 * them) */
MHS(SP_jaw_width, 1, "head/head-square", 1.0f)
MHS(SP_jaw_width, -1, "head/head-invertedtriangular", 1.0f)
MHS(SP_chin_length, 1, "chin/chin-height-incr", 1.0f)
MHS(SP_chin_length, -1, "chin/chin-height-decr", 1.0f)
MHS(SP_chin_width, 1, "chin/chin-width-incr", 1.0f)
MHS(SP_chin_width, -1, "chin/chin-width-decr", 1.0f)

/* cheeks */
MHS(SP_cheekbones, 1, "cheek/l-cheek-bones-incr", 1.0f)
MHS(SP_cheekbones, 1, "cheek/r-cheek-bones-incr", 1.0f)
MHS(SP_cheekbones, -1, "cheek/l-cheek-bones-decr", 1.0f)
MHS(SP_cheekbones, -1, "cheek/r-cheek-bones-decr", 1.0f)
MHS(SP_cheek_fullness, 1, "cheek/l-cheek-volume-incr", 1.0f)
MHS(SP_cheek_fullness, 1, "cheek/r-cheek-volume-incr", 1.0f)
MHS(SP_cheek_fullness, -1, "cheek/l-cheek-volume-decr", 1.0f)
MHS(SP_cheek_fullness, -1, "cheek/r-cheek-volume-decr", 1.0f)
