import { z } from 'zod';
import { AppError } from '../../../shared/errors';
import { getShutdownSignal } from '../runtime';
import { describeCondition } from './condition';

const PLACE_FIELDS = {
  name: z.string(),
  latitude: z.number(),
  longitude: z.number(),
  admin1: z.string().optional(),
  country: z.string().optional(),
  country_code: z.string().optional(),
};
const PLACE = z.object(PLACE_FIELDS);
const GEOCODING_FIELDS = { results: PLACE.array().optional() };
const GEOCODING = z.object(GEOCODING_FIELDS);
const VALUES = z.number().nullable().array();
const DAILY_FIELDS = {
  time: z.iso.date().array().min(1),
  weather_code: VALUES,
  temperature_2m_min: VALUES,
  temperature_2m_max: VALUES,
  precipitation_probability_max: VALUES,
};
const DAILY = z.object(DAILY_FIELDS);
const FORECAST_FIELDS = { daily: DAILY };
const FORECAST = z.object(FORECAST_FIELDS);
const RELATIVE_DAYS = new Map([
  ['today', 0],
  ['tomorrow', 1],
  ['day_after_tomorrow', 2],
]);
const MAX_DAYS = 16;

async function request(url: URL, signal: AbortSignal): Promise<unknown> {
  const response = await fetch(url, { signal, cache: 'no-store' });
  if (!response.ok) throw new AppError('weather_unavailable');
  return response.json();
}

function matchesRegion(place: z.infer<typeof PLACE>, qualifiers: string[]) {
  const names = [place.admin1, place.country, place.country_code];
  const regions = names.map((name) => name?.toLowerCase());
  return qualifiers.every((part) => regions.includes(part));
}

async function findPlace(query: string, signal: AbortSignal) {
  const parts = query.split(',').map((part) => part.trim().toLowerCase());
  const [name, ...qualifiers] = parts;
  const url = new URL('https://geocoding-api.open-meteo.com/v1/search');
  url.searchParams.set('name', name);
  url.searchParams.set('language', 'ru');
  url.searchParams.set('count', qualifiers.length ? '100' : '1');
  const raw = await request(url, signal);
  const { results } = GEOCODING.parse(raw);
  const place = results?.find((candidate) => matchesRegion(candidate, qualifiers));
  if (!place) throw new AppError('weather_place_not_found');
  return place;
}

export async function getForecast(place: string, date: string) {
  const shutdown = getShutdownSignal();
  const timeout = AbortSignal.timeout(10000);
  const signal = AbortSignal.any([shutdown, timeout]);
  try {
    const location = await findPlace(place, signal);
    const relativeDay = RELATIVE_DAYS.get(date);
    const days = relativeDay === undefined ? MAX_DAYS : relativeDay + 1;
    const url = new URL('https://api.open-meteo.com/v1/forecast');
    url.search = new URLSearchParams({
      latitude: String(location.latitude),
      longitude: String(location.longitude),
      timezone: 'auto',
      forecast_days: String(days),
      daily: 'weather_code,temperature_2m_min,temperature_2m_max,precipitation_probability_max',
    }).toString();
    const raw = await request(url, signal);
    const { daily } = FORECAST.parse(raw);
    const index = relativeDay ?? daily.time.indexOf(date);
    if (index < 0 || index >= daily.time.length) throw new AppError('weather_date_unavailable');
    const minC = daily.temperature_2m_min[index];
    const maxC = daily.temperature_2m_max[index];
    if (minC == null || maxC == null) throw new AppError('weather_unavailable');
    const names = [location.name, location.admin1, location.country].filter(Boolean);
    const label = [...new Set(names)].join(', ');
    return {
      place: label,
      date: daily.time[index],
      minC,
      maxC,
      condition: describeCondition(daily.weather_code[index] ?? null),
      precipitationProbability: daily.precipitation_probability_max[index] ?? null,
      source: 'https://open-meteo.com/',
    };
  } catch (error) {
    if (shutdown.aborted) throw new AppError('processing_stopped');
    if (error instanceof AppError) throw error;
    throw new AppError('weather_unavailable');
  }
}
