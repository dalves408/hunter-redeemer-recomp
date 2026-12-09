"""Hunter: The Reckoning - Redeemer models in Blender (and on the command line: tools/hr_model.py).

Install in Blender: Edit > Preferences > Add-ons > Install..., pick io_hunter_redeemer.zip (tools/hr_model.py zip makes
it). Then File > Import > Hunter Redeemer model (.xgg). Pick a mesh in a folder extracted from the game's .jam archives
(tools/jam.py extract) or a DLC costume's content.jam: the skeleton (.akc), materials (.agm) and textures (.dds) beside
it come along.
"""
bl_info = {
    'name': 'Hunter: The Reckoning - Redeemer models (.xgg)',
    'author': 'Hunter Redeemer recomp',
    'version': (0, 2, 0),
    'blender': (3, 6, 0),
    'location': 'File > Import / Export > Hunter Redeemer model (.xgg)',
    'description': "Imports and exports the game's character and weapon meshes with their skeletons and textures",
    'category': 'Import-Export',
}

try:
    import bpy
    from bpy.props import StringProperty
    from bpy_extras.io_utils import ExportHelper, ImportHelper
except ImportError:  # outside Blender: the converter only
    bpy = None

if bpy:
    import os
    import tempfile

    from . import export, gltf

    class ImportXgg(bpy.types.Operator, ImportHelper):
        """Import a Hunter: The Reckoning - Redeemer mesh with its skeleton and textures"""
        bl_idname = 'import_scene.hunter_redeemer_xgg'
        bl_label = 'Import Hunter Redeemer model'
        bl_options = {'REGISTER', 'UNDO'}
        filename_ext = '.xgg'
        filter_glob: StringProperty(default='*.xgg', options={'HIDDEN'})

        def execute(self, context):
            tmp = os.path.join(tempfile.gettempdir(), 'hr_import_' + os.path.basename(self.filepath) + '.glb')
            try:
                out, notes = gltf.convert(self.filepath, tmp)
            except Exception as e:  # noqa: BLE001 - shown to the user
                self.report({'ERROR'}, str(e))
                return {'CANCELLED'}
            bpy.ops.import_scene.gltf(filepath=str(out), bone_heuristic='TEMPERANCE')
            for n in notes:
                self.report({'WARNING'}, n)
            try:
                os.remove(out)
            except OSError:
                pass
            return {'FINISHED'}

    class ExportXgg(bpy.types.Operator, ExportHelper):
        """Export the selected mesh and armature over a Hunter: The Reckoning - Redeemer mesh (.xgg), keeping its
        skeleton and material names (the first time, the old file is kept as .xgg.bak)"""
        bl_idname = 'export_scene.hunter_redeemer_xgg'
        bl_label = 'Export Hunter Redeemer model'
        filename_ext = '.xgg'
        filter_glob: StringProperty(default='*.xgg', options={'HIDDEN'})

        def execute(self, context):
            target = self.filepath
            if not os.path.isfile(target):
                self.report({'ERROR'}, 'Pick the game mesh this replaces (an existing .xgg beside its .akc and .agm)')
                return {'CANCELLED'}
            tmp = os.path.join(tempfile.gettempdir(), 'hr_export_' + os.path.basename(target) + '.glb')
            sel = [o for o in context.selected_objects]
            for o in list(sel):  # the armature of a selected mesh comes along
                for m in o.modifiers if o.type == 'MESH' else []:
                    if m.type == 'ARMATURE' and m.object and m.object not in sel:
                        m.object.select_set(True)
            bpy.ops.export_scene.gltf(filepath=tmp, export_format='GLB', use_selection=True, export_skins=True,
                                      export_animations=False, export_yup=True, export_apply=False)
            bak = target + '.bak'
            if not os.path.exists(bak):
                with open(target, 'rb') as f, open(bak, 'wb') as g:
                    g.write(f.read())
            try:
                out, notes = export.convert(tmp, bak, target)
            except Exception as e:  # noqa: BLE001 - shown to the user
                self.report({'ERROR'}, str(e))
                return {'CANCELLED'}
            finally:
                try:
                    os.remove(tmp)
                except OSError:
                    pass
            for n in notes:
                self.report({'INFO'}, n)
            return {'FINISHED'}

    def _menu(self, context):
        self.layout.operator(ImportXgg.bl_idname, text='Hunter Redeemer model (.xgg)')

    def _menu_export(self, context):
        self.layout.operator(ExportXgg.bl_idname, text='Hunter Redeemer model (.xgg)')

    def register():
        bpy.utils.register_class(ImportXgg)
        bpy.utils.register_class(ExportXgg)
        bpy.types.TOPBAR_MT_file_import.append(_menu)
        bpy.types.TOPBAR_MT_file_export.append(_menu_export)

    def unregister():
        bpy.types.TOPBAR_MT_file_import.remove(_menu)
        bpy.types.TOPBAR_MT_file_export.remove(_menu_export)
        bpy.utils.unregister_class(ExportXgg)
        bpy.utils.unregister_class(ImportXgg)
