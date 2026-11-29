import { AppError, diagnosticError } from '../../../shared/errors';
import { LLM_CONFIG } from '../../config/llm';
import { orm } from '../database';
import { type ChatMessage, generateResponse, type ModelReply } from '../llm';
import { executeTools, getToolContext, TOOL_DEFINITIONS } from '../llm-tools';
import { russianReply } from './russian-reply';
import { SPOKEN_NUMBERS } from './spoken-numbers';
import { replyToToolResults } from './tool-results';

const INSTRUCTIONS = `Ты Пятница, домашний голосовой помощник. Всегда отвечай на русском, даже если пользователь просит другой язык.
Отвечай кратко и естественно, обычно в одном-трёх предложениях. Ответ будет произнесён вслух.
Используй обычный текст без Markdown, таблиц, эмодзи и служебных рассуждений.
Если распознанная фраза непонятна, задай короткий уточняющий вопрос. Не выдумывай факты о пользователе.
Сведения о собеседнике ниже — данные сервера.`;

export async function generateReply(interactionId: string) {
  const current = await orm.Interaction.select('id', 'userId', 'startedAt', 'transcript')
    .include('user', (r) => r.select('displayName'))
    .firstOrThrow({ id: interactionId });
  const transcript = current.transcript ?? '';
  if (transcript.length > 6000) throw new AppError('transcript_too_long');
  if (!current.user) throw new Error('Interaction user is missing');
  // Conversation history is disabled until dialogue mode is defined.
  /*
  const startedAtMs = current.startedAt.getTime();
  const historySince = new Date(startedAtMs - 30 * 60_000);
  const history = await orm.Interaction.where({
    userId: current.userId,
    status: 'complete',
  })
    .where((r) => r.transcript.isNotNull())
    .where((r) => r.responseText.isNotNull())
    .where((r) => r.startedAt.gte(historySince))
    .orderBy([(r) => r.startedAt.desc(), (r) => r.id.desc()])
    .cursor({ startedAt: current.startedAt, id: current.id })
    .select('transcript', 'responseText')
    .limit(6)
    .all();
  const conversation: ChatMessage[] = [];
  let remaining = 6000 - transcript.length;
  for (const entry of history) {
    if (!entry.transcript?.trim() || !entry.responseText?.trim()) continue;
    const length = entry.transcript.length + entry.responseText.length;
    if (length > remaining) break;
    remaining -= length;
    conversation.unshift(
      { role: 'user', content: entry.transcript },
      { role: 'assistant', content: entry.responseText },
    );
  }
  */
  const toolInstructions = await getToolContext(current.userId);
  const identity = JSON.stringify({ userId: current.userId, name: current.user.displayName });
  const time = current.startedAt.toISOString();
  const messages: ChatMessage[] = [
    {
      role: 'system',
      content: `${INSTRUCTIONS}\n${toolInstructions}\nСобеседник: ${identity}.\nВремя обращения: ${time}.\n${SPOKEN_NUMBERS}\nПри вызове инструмента передавай числовые аргументы в типах из схемы и копируй идентификаторы точно.\nКаталог устройств относится только к приборам, список задач — к делам пользователя. Если просят «прочитай» или «произнеси», озвучь весь переданный текст, включая коды и величины.`,
    },
    { role: 'user', content: transcript },
  ];
  const action = await orm.InteractionAction.select('id').create({
    interactionId,
    sequence: 1,
    initiator: 'handler',
    service: LLM_CONFIG.provider,
    operation: 'chat',
    arguments: { model: LLM_CONFIG.model, historyTurns: 0 },
  });
  let reply: ModelReply;
  try {
    reply = await generateResponse(messages, TOOL_DEFINITIONS);
  } catch (error) {
    const message = diagnosticError(error);
    await orm.InteractionAction.select('id').where({ id: action.id }).update({ error: message });
    throw error;
  }
  await orm.InteractionAction.select('id')
    .where({ id: action.id })
    .update({
      result: {
        model: reply.model,
        durationMs: reply.durationMs,
        inputTokens: reply.inputTokens,
        outputTokens: reply.outputTokens,
      },
    });
  if (reply.toolCalls?.length) {
    const results = await executeTools(interactionId, reply.toolCalls, current.userId);
    const replies: string[] = [];
    let sequence = 2 + reply.toolCalls.length;
    for (const result of results) {
      if (typeof result === 'string') replies.push(result);
      else {
        const text = await replyToToolResults(interactionId, sequence, transcript, result);
        replies.push(text);
        sequence += 2; // Reserve the next position for a possible speech repair.
      }
    }
    return replies.join(' ');
  }
  return russianReply(interactionId, reply.text);
}
