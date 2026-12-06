#pragma once
// Which draw-mask bit shows which weapon bone, read from the character's own model file - for every enemy,
// with nothing listed by hand.
//
// A FLVER material named "#NN#..." belongs to display group NN, and the character's live draw mask
// (CSChrModelIns +0x138) has bit NN set while that group is shown (kh-er zdraw.rs disp_group; the mask flips
// on draw/sheathe through TAE ChangeChrDrawMask). Each mesh names its material and the bone it hangs off, so
// "weapon bone B is drawn while bit NN is set" comes straight out of /chr/cXXXX.chrbnd.dcx -> cXXXX.flver.
#include <string>
#include <vector>

namespace kinetic {

struct FlverWeaponBit { std::string bone; int bit; };

// Starts reading model cXXXX in the background (once per model). Any thread.
void FlverWeaponsRequest(int model);
// The weapon bones of model cXXXX and the draw-mask bit each needs: true once read (out may be empty: no
// weapon meshes, or no "#NN#" names). False while reading, or if the read failed (logged once).
bool FlverWeaponBits(int model, std::vector<FlverWeaponBit>& out);

}
