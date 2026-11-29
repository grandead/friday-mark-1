import assert from 'node:assert/strict';
import test from 'node:test';
import { USER_ID } from '../src/config/identity';
import { TOOLS } from '../src/services/llm-tools/registry';
import { getForecast } from '../src/services/weather';

const TOOL = TOOLS.get('weather_forecast')!;
const PLACE = {
  name: 'Саратов',
  admin1: 'Саратовская область',
  country: 'Россия',
  country_code: 'RU',
  latitude: 51.5,
  longitude: 46,
};
const DAILY = {
  time: ['2026-12-31', '2027-01-01'],
  weather_code: [0, 71],
  temperature_2m_min: [1, -5],
  temperature_2m_max: [5, 0],
  precipitation_probability_max: [null, 0],
};

test('weather tool resolves tomorrow in the forecast location, including across a year boundary', async (t) => {
  const urls: URL[] = [];
  t.mock.method(globalThis, 'fetch', (url: URL) => {
    urls.push(url);
    return Response.json(
      url.hostname.startsWith('geocoding-')
        ? { results: [{ ...PLACE, country: 'Казахстан' }, PLACE] }
        : { daily: DAILY },
    );
  });
  const args = TOOL.tool.schema.parse({ place: 'Саратов, Россия', date: 'tomorrow' });
  const result = await TOOL.section.execute('weather_forecast', args, USER_ID);
  assert.equal(result.status, 'confirmed');
  assert.equal(result.reply, undefined);
  assert.equal(urls[0].searchParams.get('name'), 'саратов');
  assert.equal(urls[1].searchParams.get('timezone'), 'auto');
  assert.equal(urls[1].searchParams.get('forecast_days'), '2');
  assert.equal(urls[1].searchParams.get('latitude'), '51.5');
  assert.deepEqual(result.data, {
    place: 'Саратов, Саратовская область, Россия',
    date: '2027-01-01',
    minC: -5,
    maxC: 0,
    condition: 'небольшой снег',
    precipitationProbability: 0,
  });
  const explicit = await getForecast('Саратов', '2026-12-31');
  assert.equal(explicit.minC, 1);
  assert.equal(explicit.precipitationProbability, null);
  await assert.rejects(getForecast('Саратов', '2027-03-01'), { code: 'weather_date_unavailable' });
});

test('weather handles unknown locations, missing values and upstream failures', async (t) => {
  const fetch = t.mock.method(globalThis, 'fetch', () => Response.json({}));
  await assert.rejects(getForecast('Неизвестно', 'today'), { code: 'weather_place_not_found' });
  assert.equal(fetch.mock.callCount(), 1);
  fetch.mock.mockImplementationOnce(() => Response.json({ results: [PLACE] }), 1);
  fetch.mock.mockImplementationOnce(
    () => Response.json({ daily: { ...DAILY, temperature_2m_min: [null, null] } }),
    2,
  );
  await assert.rejects(getForecast('Саратов', 'today'), { code: 'weather_unavailable' });
  fetch.mock.mockImplementation(() => new Response(null, { status: 429 }));
  await assert.rejects(getForecast('Саратов', 'today'), { code: 'weather_unavailable' });
});
test('weather tool requires both place and a calendar date or relative day', () => {
  for (const input of [
    { place: 'Саратов' },
    { place: ' ', date: 'today' },
    { place: 'Саратов', date: '2027-02-30' },
    { place: 'Саратов', date: 'today', extra: true },
  ])
    assert.equal(TOOL.tool.schema.safeParse(input).success, false);
});
