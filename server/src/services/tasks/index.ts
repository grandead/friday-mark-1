import type { z } from 'zod';
import { orm } from '../database';
import { publish } from '../signals';
import type { TASK_STATUS } from './fields';

export { TASK_FIELDS, TASK_STATUS } from './fields';

type TaskStatus = z.infer<typeof TASK_STATUS>;
type CreateInput = { title: string; description?: string | null; userIds?: string[] };
type UpdateInput = { title?: string; description?: string | null; status?: TaskStatus };
type Target = { id: string; title?: string };

function memberTasks(userId: string) {
  return orm.Task.select('id', 'title', 'description', 'status', 'createdAt', 'createdBy')
    .where({ deletedAt: null })
    .where((task) => task.members.some((member) => member.userId.eq(userId)));
}

export function listTasks(userId: string, status?: TaskStatus) {
  const tasks = memberTasks(userId);
  const filtered = status ? tasks.where({ status }) : tasks;
  return filtered.orderBy([(task) => task.createdAt.asc(), (task) => task.id.asc()]).all();
}

export async function createTask(userId: string, { userIds = [], ...fields }: CreateInput) {
  const participants = new Set([userId, ...userIds]);
  const rows = Array.from(participants, (userId) => ({ userId }));
  const task = await orm.Task.select(
    'id',
    'title',
    'description',
    'status',
    'createdAt',
    'createdBy',
  ).create({
    ...fields,
    createdBy: userId,
    members: (members) => members.create(rows),
  });
  publish('task.updated', { id: task.id });
  return task;
}

export async function updateTask(userId: string, target: Target, input: UpdateInput) {
  const task = await memberTasks(userId).where(target).updateAll(input).first();
  if (task) publish('task.updated', { id: task.id });
  return task;
}

export async function deleteTask(userId: string, target: Target) {
  const deletedAt = new Date();
  const task = await memberTasks(userId)
    .where(target)
    .updateAll({ deletedAt, deletedBy: userId })
    .first();
  if (task) publish('task.deleted', { id: task.id });
  return task;
}
