import fs from 'node:fs';
import path from 'node:path';
import { spawn, type ChildProcess } from 'node:child_process';
import ffmpegStatic from 'ffmpeg-static';
import ffprobeStatic from 'ffprobe-static';

export const FFMPEG_PATH: string = (ffmpegStatic as unknown as string) ?? 'ffmpeg';
// ffprobe-static has no build for Linux on ARM but names a path anyway; the system's own is used there.
export const FFPROBE_PATH: string = fs.existsSync(ffprobeStatic.path) ? ffprobeStatic.path : 'ffprobe';

// The bundled ffmpeg is a static build, which crashes when it loads the system's character set tables. It
// does so for the names in every .ts file, so point it, and whatever else starts it, at none.
process.env.GCONV_PATH ??= '/nonexistent';

/** Every container a picture or video plausibly comes in, whatever its name says. No playlists among them. */
const CONTAINERS =
  'mov,mp4,matroska,webm,avi,asf,mpegts,mpeg,mpegvideo,m4v,h261,h263,h264,hevc,av1,obu,ivf,vc1,dirac,flv,live_flv,ogg,' +
  'rm,roq,nut,nsv,wtv,dv,mxf,gxf,mjpeg,mjpeg_2000,mpjpeg,smjpeg,swf,yuv4mpegpipe,' +
  'mp3,aac,ac3,eac3,flac,wav,w64,gif,apng,ico,image2,jpegxl_anim,' +
  [
    ...['bmp', 'dds', 'dpx', 'exr', 'gif', 'hdr', 'j2k', 'jpeg', 'jpegls', 'jpegxl', 'pam', 'pbm', 'pcx', 'pfm', 'pgm'],
    ...['phm', 'png', 'ppm', 'psd', 'qoi', 'sgi', 'sunrast', 'tiff', 'webp', 'xbm', 'xwd'],
  ]
    .map((format) => `${format}_pipe`)
    .join(',');

/**
 * Goes in front of every file ffmpeg or ffprobe reads. A download can be a playlist under a video's name,
 * and ffmpeg would open the addresses in it from inside your network. The protocol list alone doesn't
 * stop it: the DASH reader ignores it.
 */
export const LOCAL_ONLY = ['-protocol_whitelist', 'file', '-format_whitelist', CONTAINERS];

/** Comfortably more than the 300 characters reported on failure, small enough to never matter. */
const STDERR_TAIL = 4_000;

const children = new Set<ChildProcess>();

/** Remember a child process so it stops with the server instead of outliving it. Returns it. */
export function track<T extends ChildProcess>(child: T): T {
  children.add(child);
  const forget = () => children.delete(child);
  child.once('close', forget);
  child.once('error', forget);
  return child;
}

export function killChildren(): void {
  for (const child of children) child.kill();
}

/** Run a command to completion and resolve with its stdout; a non-zero exit rejects with the end of stderr. */
export function run(cmd: string, args: string[]): Promise<string> {
  return new Promise((resolve, reject) => {
    const proc = track(spawn(cmd, args, { stdio: ['ignore', 'pipe', 'pipe'] }));
    let stdout = '';
    // Keep only the tail: ffmpeg emits a progress line every few hundred ms and transcoding a
    // large video runs for hours, so appending the whole stream grew a string for the life of
    // the job when all that is ever read back is the last few hundred characters.
    let stderr = '';
    proc.stdout.on('data', (d) => (stdout += d));
    proc.stderr.on('data', (d) => (stderr = (stderr + d).slice(-STDERR_TAIL)));
    proc.on('error', reject);
    proc.on('close', (code) => {
      if (code === 0) resolve(stdout);
      else reject(new Error(`${path.basename(cmd)} exited with ${code}: ${stderr.slice(-300)}`));
    });
  });
}
