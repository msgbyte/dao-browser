import { readFile } from 'node:fs/promises';
import { join } from 'node:path';
import { DEFAULT_OG_IMAGE } from '@/lib/seo';

export const dynamic = 'force-static';
export const contentType = 'image/png';
export const size = {
  width: DEFAULT_OG_IMAGE.width,
  height: DEFAULT_OG_IMAGE.height,
};
export const alt = DEFAULT_OG_IMAGE.alt;

export default async function OpengraphImage() {
  const image = await readFile(join(process.cwd(), 'app/dao-command-bar.png'));
  return new Response(image, { headers: { 'Content-Type': contentType } });
}
