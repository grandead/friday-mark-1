import assert from 'node:assert/strict';
import { randomUUID } from 'node:crypto';
import test from 'node:test';
import { DEVICE_ID, USER_ID } from '../src/config/identity';
import type { ChatMessage, ToolCall } from '../src/services/llm';
import { subscribe, unsubscribe } from '../src/services/signals';
import { createAssistant } from './assistant';
import { createTestDatabase } from './database';
import { withServiceResources } from './service-resources';

const { TASKS } = await import('../src/services/llm-tools/tasks');
const { GET: listApiTasks } = await import('../src/app/api/tasks/route');

test('voice task operations use the interaction user, clarify duplicates and publish UI updates', async (t) => {
  const database = await createTestDatabase();
  t.after(database.close);
  const { db } = database;
  const { Task, TaskUser, User, Interaction, InteractionAction } = db.orm.public;
  const speaker = await User.select('id').create({ displayName: 'Лена' });
  const title = 'Купить хлеб';
  const shared = await Task.select('id').create({
    title,
    createdBy: USER_ID,
    description: 'Белый',
    members: (m) => m.create([{ userId: USER_ID }, { userId: speaker.id }]),
  });
  await Task.select('id').create({
    title: 'Секрет',
    createdBy: USER_ID,
    members: (m) => m.create({ userId: USER_ID }),
  });
  const events: string[] = [];
  const updated = subscribe('task.updated', ({ id }) => {
    events.push(`updated ${id}`);
  });
  const deleted = subscribe('task.deleted', ({ id }) => {
    events.push(`deleted ${id}`);
  });
  t.after(() => {
    unsubscribe(updated);
    unsubscribe(deleted);
  });

  async function ask(name: string, args: Record<string, unknown>, status = 'confirmed') {
    const call: ToolCall = { function: { name, arguments: args } };
    const assistant = createAssistant(db, async (messages: ChatMessage[], tools) => {
      const model = { model: 'test', durationMs: 1, inputTokens: 1, outputTokens: 1 };
      if (tools) return { ...model, text: '', toolCalls: [call] };
      assert.equal(messages.at(-1)?.tool_name, name);
      return { ...model, text: 'Ответ по списку дел.' };
    });
    const interaction = await Interaction.select('id').create({
      userId: speaker.id,
      deviceId: DEVICE_ID,
      status: 'processing',
      inputAudioKey: randomUUID(),
    });
    await assistant(interaction.id, 'Мой список дел');
    const action = await InteractionAction.select('result', 'service').firstOrThrow({
      interactionId: interaction.id,
      sequence: 2,
    });
    assert.equal(action.service, 'tasks');
    const result = action.result as { status: string; data?: unknown };
    assert.equal(result.status, status);
    return result.data;
  }

  const white = { title, description: 'Белый', status: 'Pending' };
  const rye = { title, description: 'Ржаной', status: 'Pending' };
  assert.deepEqual(await ask('tasks_add', { title, description: 'Ржаной' }), rye);
  const added = await Task.select('id', 'createdBy').firstOrThrow({ description: 'Ржаной' });
  assert.equal(added.createdBy, speaker.id);
  assert.deepEqual(await TaskUser.select('userId').where({ taskId: added.id }).all(), [
    { userId: speaker.id },
  ]);
  assert.deepEqual(await ask('tasks_list', {}), { tasks: [white, rye] });
  const context = await withServiceResources({ db }, () => TASKS.getContext!(speaker.id));
  assert.ok(context.includes(title));
  assert.ok(!context.includes('Секрет'));
  assert.ok(!context.includes('Ржаной'));

  const target = { title: 'купить  ХЛЕБ' };
  const ambiguity = await ask('tasks_delete', target, 'rejected');
  assert.deepEqual(ambiguity, {
    reason: 'ambiguous_title',
    options: [
      { ...white, occurrence: 1 },
      { ...rye, occurrence: 2 },
    ],
  });
  await ask('tasks_set_status', { ...target, occurrence: 3, status: 'Done' }, 'rejected');
  await ask('tasks_delete', { title: 'Секрет' }, 'rejected');
  await ask('tasks_list', { userId: USER_ID }, 'rejected');
  assert.deepEqual(events, [`updated ${added.id}`]);

  const first = { ...target, occurrence: 1 };
  const done = { ...white, status: 'Done' };
  assert.deepEqual(await ask('tasks_set_status', { ...first, status: 'Done' }), done);
  assert.deepEqual(await ask('tasks_list', { status: 'Pending' }), { tasks: [rye] });
  assert.deepEqual(await ask('tasks_list', { status: 'Done' }), { tasks: [done] });
  const response = await withServiceResources({ db }, listApiTasks);
  const apiTasks = await response.json();
  assert.deepEqual(
    apiTasks.map((task: { title: string; status: string }) => [task.title, task.status]),
    [
      [title, 'Done'],
      ['Секрет', 'Pending'],
    ],
  );
  assert.deepEqual(await ask('tasks_set_status', { ...first, status: 'Pending' }), white);
  await ask('tasks_delete', first);
  const archived = await Task.select('deletedBy', 'deletedAt').firstOrThrow({ id: shared.id });
  assert.equal(archived.deletedBy, speaker.id);
  assert.ok(archived.deletedAt);
  await ask('tasks_delete', target);
  assert.deepEqual(await ask('tasks_list', {}), { tasks: [] });
  const emptyContext = await withServiceResources({ db }, () => TASKS.getContext!(speaker.id));
  assert.ok(!emptyContext.includes(title));
  await ask('tasks_delete', target, 'rejected');
  assert.deepEqual(events, [
    `updated ${added.id}`,
    `updated ${shared.id}`,
    `updated ${shared.id}`,
    `deleted ${shared.id}`,
    `deleted ${added.id}`,
  ]);
});
