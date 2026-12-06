/* Our joints on the MakeHuman base: each head is the mean of the named
 * joint cubes of base.obj (the groups "joint-<name>", which MakeHuman's
 * own skeleton uses the same way), after the arm repose. The right side
 * mirrors the left exactly; the twist joints are placed in code at the
 * same fractions as the procedural skeleton's (char_body.c). Every target
 * moves a joint by the exact mean of its cubes' vertex deltas.
 *
 * MHJ(J_*, "head cubes", tail): tail is
 *   TJ(J_*)        that joint's head,
 *   TC("cubes")    the mean of other cubes,
 *   TV(index)      a base.obj vertex (original numbering),
 *   TE             the eye's front: its centre plus one eye radius along +Z.
 *
 * The spine: MakeHuman has cubes pelvis, spine-4 .. spine-1 and neck. Our
 * J_HIPS is the pelvis cube, J_SPINE spine-3, J_SPINE1 spine-2, J_SPINE2
 * spine-1 (whose cube MakeHuman's clavicles and breasts also hang from),
 * J_NECK the neck cube. MakeHuman's gaps up the spine are 4.6, 6.8, 9.3,
 * 15.3 and 15.6 cm; leaving spine-4 out gives 11.4, 9.3, 15.3 and 15.6, the
 * closest to the procedural skeleton's 8, 10, 12 and 19.
 * J_ROOT stays at the origin, on the ground under the body.
 *
 * The jaw hinges at MakeHuman's "mouth" cube (its jaw bone's head, on the
 * mid-plane between the jaw joints, just in front of the ears); its tail is the chin's
 * underside (vertex 991, MakeHuman's jaw tail).
 *
 * The toe joint is the ball of the foot (the mean of the five toes' root
 * cubes); its tail the foot's tip cube. The hand's tail is the middle
 * finger's knuckle, as before. */
MHJ(J_ROOT, "", TJ(J_HIPS))
MHJ(J_HIPS, "pelvis", TJ(J_SPINE))
MHJ(J_SPINE, "spine-3", TJ(J_SPINE1))
MHJ(J_SPINE1, "spine-2", TJ(J_SPINE2))
MHJ(J_SPINE2, "spine-1", TJ(J_NECK))
MHJ(J_NECK, "neck", TJ(J_HEAD))
MHJ(J_HEAD, "head", TC("head-2"))
MHJ(J_JAW, "mouth", TV(991))
MHJ(J_EYE_L, "l-eye", TE)
MHJ(J_SHOULDER_L, "l-clavicle", TJ(J_ARM_L))
MHJ(J_ARM_L, "l-shoulder", TJ(J_FOREARM_L))
MHJ(J_FOREARM_L, "l-elbow", TJ(J_HAND_L))
MHJ(J_HAND_L, "l-hand", TJ(J_MIDDLE1_L))
MHJ(J_THUMB1_L, "l-finger-1-1", TJ(J_THUMB2_L))
MHJ(J_THUMB2_L, "l-finger-1-2", TJ(J_THUMB3_L))
MHJ(J_THUMB3_L, "l-finger-1-3", TC("l-finger-1-4"))
MHJ(J_INDEX1_L, "l-finger-2-1", TJ(J_INDEX2_L))
MHJ(J_INDEX2_L, "l-finger-2-2", TJ(J_INDEX3_L))
MHJ(J_INDEX3_L, "l-finger-2-3", TC("l-finger-2-4"))
MHJ(J_MIDDLE1_L, "l-finger-3-1", TJ(J_MIDDLE2_L))
MHJ(J_MIDDLE2_L, "l-finger-3-2", TJ(J_MIDDLE3_L))
MHJ(J_MIDDLE3_L, "l-finger-3-3", TC("l-finger-3-4"))
MHJ(J_RING1_L, "l-finger-4-1", TJ(J_RING2_L))
MHJ(J_RING2_L, "l-finger-4-2", TJ(J_RING3_L))
MHJ(J_RING3_L, "l-finger-4-3", TC("l-finger-4-4"))
MHJ(J_PINKY1_L, "l-finger-5-1", TJ(J_PINKY2_L))
MHJ(J_PINKY2_L, "l-finger-5-2", TJ(J_PINKY3_L))
MHJ(J_PINKY3_L, "l-finger-5-3", TC("l-finger-5-4"))
MHJ(J_UPLEG_L, "l-upper-leg", TJ(J_LEG_L))
MHJ(J_LEG_L, "l-knee", TJ(J_FOOT_L))
MHJ(J_FOOT_L, "l-ankle", TJ(J_TOE_L))
MHJ(J_TOE_L, "l-toe-1-1|l-toe-2-1|l-toe-3-1|l-toe-4-1|l-toe-5-1", TC("l-foot-2"))
