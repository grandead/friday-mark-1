import type { ModelReply } from '../llm';

export function modelUsage(reply: ModelReply) {
  const {
    model,
    durationMs,
    inputTokens,
    outputTokens,
    cachedInputTokens,
    loadMs,
    promptMs,
    generationMs,
  } = reply;
  return {
    model,
    durationMs,
    inputTokens,
    outputTokens,
    ...(cachedInputTokens !== undefined && { cachedInputTokens }),
    ...(loadMs !== undefined && { loadMs }),
    ...(promptMs !== undefined && { promptMs }),
    ...(generationMs !== undefined && { generationMs }),
  };
}
