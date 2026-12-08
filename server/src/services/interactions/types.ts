export type InteractionEvent =
  | { type: 'reply_audio'; id: string }
  | { type: 'transcript'; text: string }
  | { type: 'transcription_error' | 'processing_error'; code: string; message: string };

export type InteractionAudio = {
  wav: Uint8Array;
  draft?: Promise<string | undefined>;
  path: string;
};
