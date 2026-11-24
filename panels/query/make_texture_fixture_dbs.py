"""Makes temp copies of the tiny schema-19 databases with a few HAND-INJECTED rows so the three texture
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

TINY = r"C:\dbwork\panels\skqe-test-data\schema17"


def main():
    out = sys.argv[1]
    os.makedirs(out, exist_ok=True)
    for n in ("tiny_plugins.db", "tiny_assets.db"):
        shutil.copyfile(os.path.join(TINY, n), os.path.join(out, n))
    a = sqlite3.connect(os.path.join(out, "tiny_assets.db"))
    # paths: 7 = the mesh
    a.execute("INSERT INTO paths(path_id,path,dir,name,ext,kind) VALUES(7,'meshes\\tiny\\sword.nif','meshes\\tiny','sword.nif','nif','mesh')")
    a.execute("INSERT INTO files(file_id,path_id,root_id,archive_id,size,mtime,in_data,is_winner) VALUES(8,7,1,NULL,900,1795117078,1,1)")
    a.execute("INSERT INTO nif_textures(file_id,idx,block,slot,texture,path_id) VALUES(8,0,'BSShaderTextureSet',0,'textures\\tiny\\a.dds',4)")
    a.execute("INSERT INTO nif_textures(file_id,idx,block,slot,texture,path_id) VALUES(8,1,'BSShaderTextureSet',1,'textures\\tiny\\a_n.dds',NULL)")
    # a staging root (one folder per mod) with its own loose copy of a.dds, winning over the Data copy
    a.execute("INSERT INTO roots(root_id,kind,name,path,priority,file_count,total_size) VALUES(2,'staging','Tiny Mod A','C:\\stage\\Tiny Mod A\\',1,1,136)")
    a.execute("UPDATE files SET is_winner=0 WHERE file_id=4")
    a.execute("INSERT INTO files(file_id,path_id,root_id,archive_id,size,mtime,in_data,is_winner) VALUES(9,4,2,NULL,136,1795117078,0,1)")
    a.commit()
    a.close()
    p = sqlite3.connect(os.path.join(out, "tiny_plugins.db"))
    arm = p.execute("SELECT path_id FROM ref_paths WHERE type='ARMO' AND path='ICON'").fetchone()
    wea = p.execute("SELECT path_id FROM ref_paths WHERE type='WEAP' AND path='MODL'").fetchone()
    assert arm and wea, "ref_paths has no ARMO MOD? / WEAP MODL row"
    p.execute("INSERT INTO asset_refs(form_key,plugin_no,path,path_id) VALUES(2051,0,'textures\\tiny\\a.dds',?)", (arm[0],))
    p.execute("INSERT INTO asset_refs(form_key,plugin_no,path,path_id) VALUES(2049,1,'meshes\\tiny\\sword.nif',?)", (wea[0],))
    p.commit()
    p.close()
    print("wrote", out)


if __name__ == "__main__":
    main()
