import { z } from 'zod';
import { USER_ERRORS } from '../../../../shared/user-errors.ru';
import {
  createTask,
  deleteTask,
  listTasks,
  TASK_FIELDS,
  TASK_STATUS,
  updateTask,
} from '../../tasks';
import type { ToolOutcome, ToolSection } from '../registry';

const OPTIONAL_STATUS = TASK_STATUS.optional();
const LIST = z.strictObject({ status: OPTIONAL_STATUS });
const ADD = z.strictObject(TASK_FIELDS);
const TARGET = {
  title: TASK_FIELDS.title.describe('Название задачи без вводных слов команды.'),
  occurrence: z
    .number()
    .int()
    .positive()
    .optional()
    .describe(
      'Номер среди задач с таким названием, от самой ранней. Передавай только если пользователь явно назвал номер.',
    ),
};
const REMOVE = z.strictObject(TARGET);
const SET_STATUS = z.strictObject({ ...TARGET, status: TASK_STATUS });

export const TASKS: ToolSection = {
  name: 'tasks',
  tools: [
    {
      name: 'tasks_list',
      description:
        'Только прочитать список по вопросу о делах. Без фильтра — все задачи, Pending — ожидающие, Done — выполненные.',
      schema: LIST,
    },
    {
      name: 'tasks_add',
      description:
        'Добавить дело в список ожидающих задач. Описание передавай, только если его указал пользователь.',
      schema: ADD,
    },
    {
      name: 'tasks_set_status',
      description:
        'Изменить статус задачи по названию. «Отметь задачу купить хлеб выполненной» → title «купить хлеб», status Done. «Верни задачу купить хлеб в ожидающие» → тот же title, status Pending.',
      schema: SET_STATUS,
    },
    {
      name: 'tasks_delete',
      description: 'Удалить задачу из списка дел по просьбе пользователя.',
      schema: REMOVE,
    },
  ],
  execute,
  getContext: async () =>
    'Если просят изменить список дел, сразу вызови соответствующий инструмент записи: tasks_add, tasks_set_status или tasks_delete. Для изменения или удаления передай название из запроса. Предварительно запрашивать список не требуется.',
};

type Task = Awaited<ReturnType<typeof listTasks>>[number];

function describeTask({ title, description, status }: Task) {
  return { title, description, status };
}

function describeOption(task: Task, index: number) {
  return { ...describeTask(task), occurrence: index + 1 };
}

function normalizeTitle(value: string) {
  return value.trim().toLocaleLowerCase('ru').replaceAll('ё', 'е').replace(/\s+/gu, ' ');
}

async function execute(
  name: string,
  args: Record<string, unknown>,
  userId: string,
): Promise<ToolOutcome> {
  if (name === 'tasks_list') {
    const { status } = args as z.infer<typeof LIST>;
    const rows = await listTasks(userId, status);
    const tasks = rows.map(describeTask);
    return { status: 'confirmed', data: { tasks } };
  }
  if (name === 'tasks_add') {
    const input = args as z.infer<typeof ADD>;
    const task = await createTask(userId, input);
    const data = describeTask(task);
    return { status: 'confirmed', data };
  }
  const { title, occurrence } = args as z.infer<typeof REMOVE>;
  const rows = await listTasks(userId);
  const requested = normalizeTitle(title);
  const matches = rows.filter((task) => normalizeTitle(task.title) === requested);
  if (matches.length > 1 && occurrence === undefined) {
    const options = matches.map(describeOption);
    return { status: 'rejected', data: { reason: 'ambiguous_title', options } };
  }
  const selected = matches[(occurrence ?? 1) - 1];
  if (!selected) return { status: 'rejected', reply: USER_ERRORS.task_not_found };
  const target = { id: selected.id, title: selected.title };
  let task: Task | null;
  if (name === 'tasks_delete') {
    task = await deleteTask(userId, target);
  } else {
    const { status } = args as z.infer<typeof SET_STATUS>;
    task = await updateTask(userId, target, { status });
  }
  if (!task) return { status: 'rejected', reply: USER_ERRORS.task_not_found };
  const data = describeTask(task);
  return { status: 'confirmed', data };
}
