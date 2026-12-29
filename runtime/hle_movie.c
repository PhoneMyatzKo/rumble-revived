/* Rumble Revived: the game's movies (EA's .FLM files: EAGAMES, the intro), for now skipped
   (finding 007).

   The game plays a movie with Sony's libmpeg on the IPU (sceMpegGetPicture, 0x00107490), from
   its player loop func_001B88E0, which asks sceMpegIsEnd before every picture and goes to its
   end-of-movie path (func_001B8790) when it says so. There is no IPU on the PC: until the movies
   are decoded natively (as Downhill Revived does with libmpeg2, its finding 055), every movie
   ends at once, as if skipped. */
#include "hle.h"

void hle_sceMpegIsEnd(void)  /* (sceMpeg *mp) */
{
    static int said;
    if (!said++) hle_log("  movie: skipped (no movie decoder yet)\n");
    RET(1);
}
