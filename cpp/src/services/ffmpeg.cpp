#include "core/paths.hpp"
#include "services/media_files.hpp"

namespace sakuya {
namespace {

/** Every container a picture or video plausibly comes in, whatever its name says. No playlists among them. */
#define CONTAINERS \
  "mov,mp4,matroska,webm,avi,asf,mpegts,mpeg,mpegvideo,m4v,h261,h263,h264,hevc,av1,obu,ivf,vc1,dirac,flv,live_flv,ogg," \
  "rm,roq,nut,nsv,wtv,dv,mxf,gxf,mjpeg,mjpeg_2000,mpjpeg,smjpeg,swf,yuv4mpegpipe," \
  "mp3,aac,ac3,eac3,flac,wav,w64,gif,apng,ico,image2,jpegxl_anim," \
  "bmp_pipe,dds_pipe,dpx_pipe,exr_pipe,gif_pipe,hdr_pipe,j2k_pipe,jpeg_pipe,jpegls_pipe,jpegxl_pipe,pam_pipe,pbm_pipe," \
  "pcx_pipe,pfm_pipe,pgm_pipe,phm_pipe,png_pipe,ppm_pipe,psd_pipe,qoi_pipe,sgi_pipe,sunrast_pipe,tiff_pipe,webp_pipe," \
  "xbm_pipe,xwd_pipe"

}  // namespace

const std::string& ffmpegPath() {
  static const std::string& path = *new std::string(findProgram("ffmpeg").value_or("ffmpeg"));
  return path;
}
const std::string& ffprobePath() {
  static const std::string& path = *new std::string(findProgram("ffprobe").value_or("ffprobe"));
  return path;
}

const std::vector<std::string>& localOnly() {
  // The protocol list alone doesn't stop a playlist: the DASH reader ignores it.
  static const auto& args = *new std::vector<std::string>{"-protocol_whitelist", "file", "-format_whitelist", CONTAINERS};
  return args;
}

}  // namespace sakuya
