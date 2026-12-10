/* Landmarks on the MakeHuman base: each is the mean of a frozen set of
 * base.obj vertices (original numbering) or of a joint cube, after the arm
 * repose; every target moves it by the mean of the set's deltas. Only the
 * left side is listed: the right side's landmark uses the mirrored
 * vertices (the build fails if one has no exact mirror).
 *
 * LMV(L_*, vertices...)  the mean of these vertices
 * LMC(L_*, "cube")       the mean of joint cube "joint-<cube>"
 *
 * How each set was found (on the unmodified base.obj, decimetres):
 *  - head top: the highest vertex of the mid-plane (881, y 8.49);
 *  - head back: the rearmost mid-plane vertex of the skull (5389, z -0.392,
 *    at brow height);
 *  - brow: the glabella, the foremost mid-plane vertex of the forehead
 *    above the eyes (237, 2.8 cm above the eye centres);
 *  - head centre: the midpoint of the brow and the head's back (the head's
 *    long axis at brow height);
 *  - nose bridge: the deepest mid-plane point between the brow and the nose
 *    tip (132, the sellion, at eye height);
 *  - nose tip: the foremost mid-plane vertex of the face (297);
 *  - mouth: the lips' meeting line on the mid-plane, the mean of the upper
 *    lip's lowest edge vertex (474) and the lower lip's top edge vertex
 *    (493). The lips are separate surfaces that join at the corners: the
 *    edge loops from 474 and 493 meet there;
 *  - mouth corner: where those two loops meet, their outermost vertex
 *    (7192 left);
 *  - chin: the front of the chin's underside (5296), between the chin's
 *    most prominent point and MakeHuman's jaw tail (991) beneath it;
 *  - jaw: the skin at the jaw's angle (7465): the outermost vertex 6 cm
 *    below the ear's centre at the ear's depth;
 *  - ear: the ear's centre, the mean of the 189 vertices that the ear-scale
 *    target (ears/l-ear-scale-incr) moves by more than half its largest
 *    delta;
 *  - pubis: the front of the pubic mound on the mid-plane (4335), 4 cm
 *    below the hip joints;
 *  - nipple: MakeHuman's breast bone's tail (8451 left);
 *  - heel: the rearmost vertex of the foot (12442 left);
 *  - toe tip: the foremost vertex of the foot, the big toe's tip (11551 left);
 *  - fingertip: the index finger's tip cube (inside the fingertip, as the
 *    procedural skeleton placed it). */
LMV(L_HEAD_TOP, 881)
LMV(L_HEAD_CENTER, 237, 5389)
LMV(L_HEAD_BACK, 5389)
LMV(L_CHIN, 5296)
LMV(L_MOUTH, 474, 493)
LMV(L_MOUTH_L, 7192)
LMV(L_NOSE_TIP, 297)
LMV(L_NOSE_BRIDGE, 132)
LMV(L_EAR_L,
    7036, 7037, 7038, 7039, 7441, 7458, 7459, 7467, 7564, 7565, 7570, 7571, 7572, 7573, 7574, 7575,
    7576, 7577, 7578, 7579, 7580, 7581, 7586, 7587, 7588, 7613, 7614, 7634, 7635, 7636, 7637, 7642,
    7643, 7648, 7654, 7660, 7675, 7686, 7690, 7691, 7696, 7697, 7698, 7699, 7700, 7701, 7702, 11707,
    11712, 11713, 11798, 11801, 11806, 11812, 11813, 11814, 11844, 11845, 11846, 11847, 11848, 11854, 11880, 11881,
    11882, 11883, 11884, 11891, 11970, 11973, 11977, 11980, 11983, 11985, 11990, 11994, 11995, 11996, 11997, 11998,
    11999, 12000, 12001, 12002, 12003, 12004, 12005, 12006, 12007, 12008, 12009, 12010, 12012, 12013, 12014, 12015,
    12016, 12018, 12019, 12020, 12021, 12022, 12024, 12025, 12026, 12027, 12028, 12030, 12031, 12034, 12035, 12036,
    12037, 12038, 12040, 12041, 12042, 12043, 12044, 12046, 12049, 12050, 12053, 12056, 12057, 12058, 12059, 12060,
    12063, 12065, 12066, 12068, 12071, 12072, 12075, 12078, 12081, 12087, 12155, 12156, 12158, 12159, 12160, 12161,
    12162, 12163, 12208, 12211, 12214, 12257, 12263, 12264, 12269, 12321, 12322, 12324, 12325, 12326, 12327, 12328,
    12329, 12330, 12331, 12332, 12333, 12335, 12336, 12338, 12339, 12340, 12342, 12345, 12347, 12349, 12350, 12351,
    12352, 12353, 12355, 12356, 12357, 12358, 12359, 12360, 12361, 12362, 12364, 12365, 12366)
LMV(L_BROW, 237)
LMV(L_PUBIS, 4335)
LMV(L_NIPPLE_L, 8451)
LMV(L_HEEL_L, 12442)
LMV(L_TOETIP_L, 11551)
LMC(L_FINGERTIP_L, "l-finger-2-4")
LMV(L_JAW_L, 7465)
