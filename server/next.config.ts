import type { NextConfig } from 'next';

const config: NextConfig = {
  experimental: { turbopackFileSystemCacheForDev: false },
  serverExternalPackages: ['@prisma/orm-postgres', 'pg', 'sherpa-onnx-node'],
};
export default config;
