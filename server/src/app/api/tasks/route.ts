import { z } from 'zod';
import { USER_ID } from '@/config/identity';
import { createTask, listTasks, TASK_FIELDS } from '@/services/tasks';
import { taskErrorResponse } from './_lib/task-error-response';

export async function GET() {
  try {
    const tasks = await listTasks(USER_ID);
    return Response.json(tasks);
  } catch (error) {
    return taskErrorResponse(error);
  }
}

export async function POST(request: Request) {
  try {
    const body = await request.json();
    const input = INPUT_SCHEMA.parse(body);
    const task = await createTask(USER_ID, input);
    return Response.json(task, { status: 201 });
  } catch (error) {
    return taskErrorResponse(error);
  }
}

const USER_ID_FIELD = z.uuidv7();
const CREATE_FIELDS = { ...TASK_FIELDS, userIds: z.array(USER_ID_FIELD).optional() };
const INPUT_SCHEMA = z.strictObject(CREATE_FIELDS);
