import { execFile } from 'node:child_process';
import { randomUUID } from 'node:crypto';
import { access, rename, rm } from 'node:fs/promises';
import { promisify } from 'node:util';
import { recordingPath } from '@/config/paths';

const EXEC_FILE = promisify(execFile);

export async function speakerAudio(key: string) {
  const speakerKey = key.replace(/\.wav$/, '.speaker.wav');
  const destination = recordingPath(speakerKey);
  try {
    await access(destination);
    return speakerKey;
  } catch (error) {
    if ((error as NodeJS.ErrnoException).code !== 'ENOENT') throw error;
  }
  const source = recordingPath(key);
  const temporary = `${destination}.${randomUUID()}.partial`;
  try {
    await EXEC_FILE('ffmpeg', [
      '-nostdin',
      '-v',
      'error',
      '-i',
      source,
      '-map',
      '0:a:0',
      '-ac',
      '1',
      '-ar',
      '12000',
      '-c:a',
      'adpcm_ima_wav',
      '-block_size',
      '256',
      '-map_metadata',
      '-1',
      '-fflags',
      '+bitexact',
      '-f',
      'wav',
      temporary,
    ]);
    await rename(temporary, destination);
    return speakerKey;
  } finally {
    await rm(temporary, { force: true });
  }
}
