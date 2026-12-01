import assert from 'node:assert/strict';
import { lstatSync, mkdtempSync, realpathSync, rmdirSync, unlinkSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { dirname, isAbsolute, join, parse, relative, sep } from 'node:path';
import { fileURLToPath } from 'node:url';

function includesPath(parent, path) {
  const rel = relative(parent, path);
  return !isAbsolute(rel) && rel !== '..' && !rel.startsWith(`..${sep}`);
}

export function testStorage(prefix) {
  const parent = realpathSync(tmpdir());
  const repo = realpathSync(fileURLToPath(new URL('../../../../', import.meta.url)));
  assert.ok(parent !== parse(parent).root && !includesPath(repo, parent) && !includesPath(parent, repo));
  const dir = realpathSync(mkdtempSync(join(parent, prefix)));
  assert.equal(dirname(dir), parent);

  function remove(names) {
    assert.equal(realpathSync(dir), dir);
    for (const name of names) {
      assert.match(name, /^[a-z0-9][a-z0-9._-]+$/);
      const file = join(dir, name);
      if (!lstatSync(file, { throwIfNoEntry: false })) continue;
      assert.equal(realpathSync(file), file);
      assert.ok(lstatSync(file).isFile());
      unlinkSync(file);
    }
  }

  return { dir, remove, cleanup(names) { remove(names); rmdirSync(dir); } };
}
