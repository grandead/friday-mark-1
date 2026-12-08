import type { z } from 'zod';
import { DeviceModelCode, smartHumidifier2 } from '../../../smart-home';

const MODE_NAMES = { manual: 'ручной', constantHumidity: 'поддержание влажности' };
const LEVEL_NAMES = ['первый', 'второй', 'третий'];
const FAULT_NAMES = {
  none: 'нет ошибок',
  waterShortage: 'недостаточно воды',
  tankSeparated: 'бак отделён',
};

export const SMART_HUMIDIFIER_2 = {
  code: DeviceModelCode.XiaomiSmartHumidifier2,
  tools: [
    {
      name: 'xiaomi_humidifier_get_state',
      description:
        'Прочитать состояние Xiaomi Smart Humidifier 2: влажность, температура, режим, уровень, цель, работа, ошибки, вода, бак, звук, индикаторы и защиты. Не заменяет настройку.',
      schema: smartHumidifier2.GET_STATE_SCHEMA,
      run: smartHumidifier2.getState,
      describe: describeState,
    },
    {
      name: 'xiaomi_humidifier_set_power',
      description: 'Включить или выключить сам Xiaomi Smart Humidifier 2 по явной просьбе.',
      schema: smartHumidifier2.SET_POWER_SCHEMA,
      run: smartHumidifier2.setPower,
      describe: (state: smartHumidifier2.HumidifierState) =>
        state.power ? 'включён.' : 'выключен.',
    },
    {
      name: 'xiaomi_humidifier_set_level',
      description:
        'Установить ручную интенсивность Xiaomi Smart Humidifier 2 от 1 до 3, максимум 3. Для запуска увлажнения с выбранной интенсивностью передай powerOn=true в этом же вызове. Для поддержания влажности используй xiaomi_humidifier_maintain_humidity.',
      schema: smartHumidifier2.SET_MANUAL_LEVEL_SCHEMA,
      run: smartHumidifier2.setLevel,
      powerOn: smartHumidifier2.setPower,
      describe: (
        _state: smartHumidifier2.HumidifierState,
        args: z.infer<typeof smartHumidifier2.SET_LEVEL_SCHEMA>,
      ) => `Выставила ${LEVEL_NAMES[args.level - 1]} уровень увлажнения.`,
    },
    {
      name: 'xiaomi_humidifier_set_mode',
      description:
        'Выбрать режим Xiaomi Smart Humidifier 2 без изменения питания: manual — ручной, constantHumidity — поддержание влажности. Для просьбы начать поддержание сейчас используй xiaomi_humidifier_maintain_humidity.',
      schema: smartHumidifier2.SET_MODE_SCHEMA,
      run: smartHumidifier2.setMode,
      describe: (
        _state: smartHumidifier2.HumidifierState,
        args: z.infer<typeof smartHumidifier2.SET_MODE_SCHEMA>,
      ) => `Выбрала режим «${MODE_NAMES[args.mode]}».`,
    },
    {
      name: 'xiaomi_humidifier_set_target_humidity',
      description:
        'Только задать целевую влажность Xiaomi Smart Humidifier 2 от 40 до 70 процентов, шаг 1. Питание и режим не меняются. Для просьбы поддерживать заданную влажность сейчас используй xiaomi_humidifier_maintain_humidity.',
      schema: smartHumidifier2.SET_TARGET_HUMIDITY_SCHEMA,
      run: smartHumidifier2.setTargetHumidity,
      describe: (state: smartHumidifier2.HumidifierState) =>
        `Задала целевую влажность ${state.targetHumidity} процентов.`,
    },
    {
      name: 'xiaomi_humidifier_maintain_humidity',
      description:
        'Начать поддерживать влажность с помощью Xiaomi Smart Humidifier 2. Передай запрошенную цель от 40 до 70 процентов целым числом. Если цель не названа, используй сохранённую и не передавай targetHumidity. Прибор включится из ожидания только если измеренная влажность ниже цели. Сервер сам проверит влажность. Для сохранения настроек на потом используй set_mode и set_target_humidity по необходимости.',
      schema: smartHumidifier2.MAINTAIN_HUMIDITY_SCHEMA,
      run: smartHumidifier2.maintainHumidity,
      describe: describeHumidityMaintenance,
      invalidReply:
        'Целевая влажность должна быть целым числом от сорока до семидесяти процентов. Какую влажность поддерживать?',
    },
    {
      name: 'xiaomi_humidifier_set_buzzer',
      description: 'Включить или выключить звуковые сигналы Xiaomi Smart Humidifier 2.',
      schema: smartHumidifier2.SET_BUZZER_SCHEMA,
      run: smartHumidifier2.setBuzzer,
      describe: (state: smartHumidifier2.HumidifierState) =>
        `Звуковые сигналы ${state.buzzer ? 'включены' : 'выключены'}.`,
    },
    {
      name: 'xiaomi_humidifier_set_indicator',
      description: 'Включить или выключить индикаторы Xiaomi Smart Humidifier 2.',
      schema: smartHumidifier2.SET_INDICATOR_SCHEMA,
      run: smartHumidifier2.setIndicator,
      describe: (state: smartHumidifier2.HumidifierState) =>
        `Индикаторы ${state.indicator ? 'включены' : 'выключены'}.`,
    },
    {
      name: 'xiaomi_humidifier_set_overwet_protection',
      description:
        'Включить или выключить защиту от избыточной влажности Xiaomi Smart Humidifier 2 по явной просьбе. Не отключает защиту от отсутствия воды.',
      schema: smartHumidifier2.SET_OVERWET_PROTECTION_SCHEMA,
      run: smartHumidifier2.setOverwetProtection,
      describe: (state: smartHumidifier2.HumidifierState) =>
        `Защита от избыточной влажности ${state.overwetProtection ? 'включена' : 'выключена'}.`,
    },
    {
      name: 'xiaomi_humidifier_set_constant_protection',
      description:
        'Включить или выключить защитное отключение в режиме постоянной влажности Xiaomi Smart Humidifier 2 по явной просьбе. Это отдельный параметр защиты, а не переключение режима.',
      schema: smartHumidifier2.SET_CONSTANT_PROTECTION_SCHEMA,
      run: smartHumidifier2.setConstantProtection,
      describe: (state: smartHumidifier2.HumidifierState) =>
        `Защита в режиме постоянной влажности ${state.constantProtection ? 'включена' : 'выключена'}.`,
    },
  ],
} as const;

function describeHumidityMaintenance(state: smartHumidifier2.HumidifierState) {
  if (state.targetHumidity === undefined) {
    return 'Выбрала режим поддержания. Целевую влажность прочитать не удалось.';
  }
  const target = `Выбрала поддержание влажности с целью ${state.targetHumidity} процентов.`;
  if (state.power) return `${target} Увлажнитель включён.`;
  if (state.humiditySensorFault || state.humidity === undefined) {
    return `${target} Текущую влажность проверить не удалось. Увлажнитель остался выключен.`;
  }
  return `${target} Влажность уже достигла цели или выше. Увлажнитель остался выключен.`;
}

function describeState(state: smartHumidifier2.HumidifierState) {
  const parts = [
    state.power ? 'включён.' : 'выключен.',
    state.humidity === undefined ? undefined : `Влажность ${state.humidity} процентов.`,
    state.temperature === undefined ? undefined : `Температура ${state.temperature} градусов.`,
    state.mode === undefined ? undefined : `Режим: ${MODE_NAMES[state.mode]}.`,
    state.level === undefined
      ? undefined
      : state.level === 4
        ? 'Выбрано поддержание влажности.'
        : `Уровень увлажнения ${state.level}.`,
    state.targetHumidity === undefined ? undefined : `Целевая влажность ${state.targetHumidity}%.`,
    state.status === undefined
      ? undefined
      : state.status === 'humidifying'
        ? 'Идёт увлажнение.'
        : 'Ожидание.',
    state.fault === undefined ? undefined : `Диагностика: ${FAULT_NAMES[state.fault]}.`,
    state.buzzer === undefined
      ? undefined
      : `Звуковые сигналы ${state.buzzer ? 'включены' : 'выключены'}.`,
    state.indicator === undefined
      ? undefined
      : `Индикаторы ${state.indicator ? 'включены' : 'выключены'}.`,
    state.tankLifted ? 'Бак снят.' : undefined,
    state.waterShortage ? 'Недостаточно воды.' : undefined,
    state.humiditySensorFault ? 'Ошибка датчика влажности.' : undefined,
    state.temperatureSensorFault ? 'Ошибка датчика температуры.' : undefined,
    state.overwetProtection === undefined
      ? undefined
      : `Защита от избыточной влажности ${state.overwetProtection ? 'включена' : 'выключена'}.`,
    state.constantProtection === undefined
      ? undefined
      : `Защита в режиме постоянной влажности ${state.constantProtection ? 'включена' : 'выключена'}.`,
    state.overwetProtectionActive ? 'Сработала защита от избыточной влажности.' : undefined,
    state.constantProtectionActive ? 'Сработала защита в режиме постоянной влажности.' : undefined,
  ];
  return parts.filter((part) => part !== undefined).join(' ');
}
