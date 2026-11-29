import { z } from 'zod';
import { USER_ID } from '@/config/identity';
import { deleteTask, TASK_FIELDS, TASK_STATUS, updateTask } from '@/services/tasks';
import { errorResponse } from '../../../../../shared/errors';
import { taskErrorResponse } from '../_lib/task-error-response';

type Context = { params: Promise<{ id: string }> };

export async function PATCH(request: Request, context: Context) {
  try {
    const params = await context.params;
    const id = TASK_ID.parse(params.id);
    const body = await request.json();
    const input = INPUT_SCHEMA.parse(body);
    const task = await updateTask(USER_ID, { id }, input);
    if (!task) {
      const error = errorResponse('task_not_found');
      return Response.json(error, { status: 404 });
    }
    return Response.json(task);
  } catch (error) {
    return taskErrorResponse(error);
  }
}

export async function DELETE(_request: Request, context: Context) {
  try {
    const params = await context.params;
    const id = TASK_ID.parse(params.id);
    const task = await deleteTask(USER_ID, { id });
    if (!task) {
      const error = errorResponse('task_not_found');
      return Response.json(error, { status: 404 });
    }
    return new Response(null, { status: 204 });
  } catch (error) {
    return taskErrorResponse(error);
  }
}

const TASK_ID = z.uuidv7();
const INPUT_FIELDS = { ...TASK_FIELDS, status: TASK_STATUS };
const INPUT_SCHEMA = z
  .strictObject(INPUT_FIELDS)
  .partial()
  .refine((input) => Object.keys(input).length > 0);
