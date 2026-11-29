import { z } from 'zod';
import { AppError } from '../../../../shared/errors';
import { USER_ERRORS } from '../../../../shared/user-errors.ru';
import { getForecast } from '../../weather';
import type { ToolOutcome, ToolSection } from '../registry';

const RELATIVE_DATE = z.enum(['today', 'tomorrow', 'day_after_tomorrow']);
const FORECAST_DATE = z.iso
  .date()
  .or(RELATIVE_DATE)
  .describe(
    'Точная дата в формате ГГГГ-ММ-ДД. Для «сегодня», «завтра», «послезавтра» передавай today, tomorrow, day_after_tomorrow соответственно.',
  );
const ARGUMENTS = z.strictObject({
  place: z
    .string()
    .trim()
    .min(2)
    .max(160)
    .describe(
      'Название населённого пункта в именительном падеже. При необходимости добавь регион или страну через запятую.',
    ),
  date: FORECAST_DATE,
});
export const WEATHER: ToolSection = {
  name: 'weather',
  tools: [
    {
      name: 'weather_forecast',
      description:
        'Получить прогноз погоды на один день. Если место не названо, уточни его. Если день не назван, используй today.',
      schema: ARGUMENTS,
      invalidReply: 'Повторите запрос, указав населённый пункт и дату прогноза.',
    },
  ],
  execute: forecast,
};

async function forecast(_name: string, parameters: Record<string, unknown>): Promise<ToolOutcome> {
  const { place, date } = parameters as z.infer<typeof ARGUMENTS>;
  try {
    const { source: _source, ...data } = await getForecast(place, date);
    return { status: 'confirmed', data };
  } catch (error) {
    if (
      error instanceof AppError &&
      (error.code === 'weather_place_not_found' || error.code === 'weather_date_unavailable')
    ) {
      return { status: 'rejected', reply: USER_ERRORS[error.code] };
    }
    throw error;
  }
}
