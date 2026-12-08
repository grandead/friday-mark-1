import { z } from 'zod';
import { AppError, diagnosticError } from '../../../../shared/errors';
import { USER_ERRORS } from '../../../../shared/user-errors.ru';
import {
  DeviceCommandError,
  type DeviceModelCode,
  type MiioCredentials,
  type SyncleoCredentials,
} from '../../smart-home';
import type { ToolOutcome } from '../registry';
import { BALLU_ASP100 } from './devices/ballu-asp100';
import { QINGPING_AIR_MONITOR_LITE } from './devices/qingping-air-monitor-lite';
import { SMART_HUMIDIFIER_2 } from './devices/smart-humidifier2';
import { SMARTMI_FRESH_AIR } from './devices/smartmi-fresh-air';
import { getDevice } from './get-device';

export const VOICE_MODELS = {
  [SMART_HUMIDIFIER_2.code]: SMART_HUMIDIFIER_2,
  [SMARTMI_FRESH_AIR.code]: SMARTMI_FRESH_AIR,
  [BALLU_ASP100.code]: BALLU_ASP100,
  [QINGPING_AIR_MONITOR_LITE.code]: QINGPING_AIR_MONITOR_LITE,
} satisfies Record<DeviceModelCode, unknown>;
type Value = string | number | boolean;
type DeviceState = Record<string, Value | undefined>;
type Credentials = MiioCredentials | SyncleoCredentials;
const TARGET = {
  deviceId: z.uuid().describe('Точный id устройства из каталога. Не придумывай id.'),
};
const POWER_ON = z
  .boolean()
  .optional()
  .describe('Включить прибор для работы с выбранной настройкой.');
type BoundTool = {
  name: string;
  description: string;
  invalidReply?: string;
  model: DeviceModelCode;
  schema: z.ZodType<Record<string, Value>>;
  run(credentials: Credentials, args: Record<string, unknown>): Promise<DeviceState>;
  powerOn?(credentials: Credentials, args: { power: boolean }): Promise<DeviceState>;
  describe(state: DeviceState, args: Record<string, unknown>): string;
};
export const HOME_TOOLS: BoundTool[] = [];

for (const model of Object.values(VOICE_MODELS)) {
  for (const tool of model.tools) {
    const target = 'powerOn' in tool ? { ...TARGET, powerOn: POWER_ON } : TARGET;
    const schema = tool.schema.extend(target);
    HOME_TOOLS.push({ ...tool, model: model.code, schema });
  }
}

export async function executeHomeTool(
  name: string,
  parameters: Record<string, unknown>,
): Promise<ToolOutcome> {
  const tool = HOME_TOOLS.find((entry) => entry.name === name);
  if (!tool) throw new Error(`Unknown home tool: ${name}`);
  const { deviceId, powerOn, ...args } = parameters as {
    deviceId: string;
    powerOn?: boolean;
    [key: string]: unknown;
  };
  const data: { deviceId: string; powerOnConfirmed?: true } = { deviceId };
  const device = await getDevice(deviceId);
  if (!device) {
    return {
      reply: 'Не нашла этот прибор. Как он называется?',
      status: 'rejected',
    };
  }
  if (device.model !== tool.model) {
    return { reply: USER_ERRORS.device_model_mismatch, data, status: 'rejected' };
  }
  const location = `«${device.name}» в комнате «${device.room}»`;
  let activation = '';
  try {
    if (powerOn && tool.powerOn) {
      await tool.powerOn(device.credentials, { power: true });
      data.powerOnConfirmed = true;
      activation = `Включила ${location}. `;
    }
    const state = await tool.run(device.credentials, args);
    if (data.powerOnConfirmed && state.power !== true) {
      throw new DeviceCommandError('not_confirmed');
    }
    const description = tool.describe(state, args);
    let reply: string;
    let followUp: string;
    if (name.endsWith('_set_power')) {
      const verb = state.power ? 'Включила' : 'Выключила';
      reply = `${verb} ${location}.`;
      followUp = `${verb} его.`;
    } else if (name.endsWith('_get_state')) {
      reply = `Прибор ${location} ${description}`;
      followUp = `Он ${description}`;
    } else {
      const tail = description.slice(1);
      reply = `На приборе ${location} ${description[0].toLowerCase()}${tail}`;
      followUp = description[0].toUpperCase() + tail;
    }
    const entries = Object.entries(state);
    const defined = entries.filter((entry): entry is [string, Value] => entry[1] !== undefined);
    return {
      reply: activation + reply,
      continuation: { subject: deviceId, reply: activation + followUp },
      data: { ...data, state: Object.fromEntries(defined) },
      status: 'confirmed',
    };
  } catch (cause) {
    if (!(cause instanceof DeviceCommandError) && !data.powerOnConfirmed) throw cause;
    const failure =
      cause instanceof AppError ? new AppError(cause.code) : new AppError('internal_error');
    let reply: string;
    if (failure.code === 'device_unreachable') {
      reply = `Прибор ${location} не ответил. Проверьте, есть ли питание и связь.`;
    } else if (failure.code === 'not_confirmed') {
      reply = `Прибор ${location} не подтвердил изменение.`;
    } else {
      reply = `С прибором ${location} возникла проблема. ${USER_ERRORS[failure.code]}`;
    }
    const error = diagnosticError(failure);
    return { reply: activation + reply, data, error, errorCode: failure.code, status: 'failed' };
  }
}
