"""Makes temp copies of the tiny schema-20 databases (plugin database schema 20, assets database schema 7) with a few HAND-INJECTED rows so the three texture
questions have something to answer (the tiny Data folder has no mesh and no record that names a texture):

  assets:  a loose mesh meshes\\tiny\\sword.nif whose textures are textures\\tiny\\a.dds (slot 0) and a
           texture that exists nowhere (slot 1); a second root "Tiny Mod A" (a staging folder) holding a loose
           copy of textures\\tiny\\a.dds, so "mods with file" names a mod.
  plugins: ARMO TinyCuirass names textures\\tiny\\a.dds itself (direct); WEAP TinySword names the mesh (via the mesh).

usage: make_texture_fixture_dbs.py <out dir>      writes <out dir>\\tiny_plugins.db and tiny_assets.db
"""
import os
import shutil
import sqlite3
import sys

TINY = r"C:\dbwork\panels\skqe-test-data\schema20"  # regenerate: skqe_tests.exe --make-tiny <folder>


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    for n in ("tiny_plugins.db", "tiny_assets.db"):
        shutil.copyfile(os.path.join(TINY, n), os.path.join(out, n))
    a = sqlite3.connect(os.path.join(out, "tiny_assets.db"))
    # The ids of the tiny databases depend on how they were made: look them up by path, then add the new rows
    # after the highest existing ids.
    tex = a.execute("SELECT path_id FROM paths WHERE path='textures\\tiny\\a.dds'").fetchone()
    assert tex, "tiny_assets.db has no textures\\tiny\\a.dds"
    tex = tex[0]
    loose = a.execute("SELECT file_id FROM files WHERE path_id=? AND archive_id IS NULL AND root_id=1", (tex,)).fetchone()
    assert loose, "tiny_assets.db has no loose textures\\tiny\\a.dds in Data"
    loose = loose[0]
    mesh_path = a.execute("SELECT max(path_id) + 1 FROM paths").fetchone()[0]
    mesh_file = a.execute("SELECT max(file_id) + 1 FROM files").fetchone()[0]
    staged_file = mesh_file + 1
    stage_root = a.execute("SELECT max(root_id) + 1 FROM roots").fetchone()[0]
    a.execute("INSERT INTO paths(path_id,path,dir,name,ext,kind) VALUES(?,'meshes\\tiny\\sword.nif','meshes\\tiny','sword.nif','nif','mesh')", (mesh_path,))
    a.execute("INSERT INTO files(file_id,path_id,root_id,archive_id,size,mtime,in_data,is_winner) VALUES(?,?,1,NULL,900,1795117078,1,1)", (mesh_file, mesh_path))
    a.execute("INSERT INTO nif_textures(file_id,idx,block,slot,texture,raw,name,path_id) VALUES(?,0,'BSShaderTextureSet',0,'textures\\tiny\\a.dds','textures\\tiny\\a.dds','a.dds',?)", (mesh_file, tex))
    a.execute("INSERT INTO nif_textures(file_id,idx,block,slot,texture,raw,name,path_id) VALUES(?,1,'BSShaderTextureSet',1,'textures\\tiny\\a_n.dds','textures\\tiny\\a_n.dds','a_n.dds',NULL)", (mesh_file,))
    # a staging root (one folder per mod) with its own loose copy of a.dds, winning over the Data copy
    a.execute("INSERT INTO roots(root_id,kind,name,path,priority,file_count,total_size) VALUES(?,'staging','Tiny Mod A','C:\\stage\\Tiny Mod A\\',1,1,136)", (stage_root,))
    a.execute("UPDATE files SET is_winner=0 WHERE file_id=?", (loose,))
    a.execute("INSERT INTO files(file_id,path_id,root_id,archive_id,size,mtime,in_data,is_winner) VALUES(?,?,?,NULL,136,1795117078,0,1)", (staged_file, tex, stage_root))
    a.commit()
    a.close()
    p = sqlite3.connect(os.path.join(out, "tiny_plugins.db"))
    arm = p.execute("SELECT path_id FROM ref_paths WHERE type='ARMO' AND path='ICON'").fetchone()
    wea = p.execute("SELECT path_id FROM ref_paths WHERE type='WEAP' AND path='MODL'").fetchone()
    assert arm and wea, "ref_paths has no ARMO ICON / WEAP MODL row"
    assert p.execute("SELECT 1 FROM forms WHERE form_key=2051 AND plugin_no=0 AND type='ARMO'").fetchone(), "no ARMO TinyCuirass"
    assert p.execute("SELECT 1 FROM forms WHERE form_key=2049 AND plugin_no=1 AND type='WEAP'").fetchone(), "no WEAP TinySword in TinyPatch"
    # schema 20 rows: one plain name per row, with the form's forms.id, the position, the kind, the name as the plugin stores it and
    # the file name alone (the lookups of dbq's texture and file questions go through `name`)
    for key, plug, path, field, kind, name in ((2051, 0, 'textures\\tiny\\a.dds', arm[0], 'texture', 'a.dds'), (2049, 1, 'meshes\\tiny\\sword.nif', wea[0], 'mesh', 'sword.nif')):
        fid = p.execute("SELECT id FROM forms WHERE form_key=? AND plugin_no=?", (key, plug)).fetchone()[0]
        p.execute("INSERT INTO asset_refs(form_key,plugin_no,path,path_id,form_id,idx,kind,raw,name,alt) VALUES(?,?,?,?,?,0,?,?,?,0)", (key, plug, path, field, fid, kind, path, name))
    p.commit()
    p.close()
    print("wrote", out)


if __name__ == "__main__":
    main()
