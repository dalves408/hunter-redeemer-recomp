"""Hunter: The Reckoning - Redeemer models in Blender (and on the command line: tools/hr_model.py).

Install in Blender: Edit > Preferences > Add-ons > Install..., pick io_hunter_redeemer.zip (tools/hr_model.py zip makes
it). Then File > Import > Hunter Redeemer model (.xgg). Pick a mesh in a folder extracted from the game's .jam archives
(tools/jam.py extract) or a DLC costume's content.jam: the skeleton (.akc), materials (.agm) and textures (.dds) beside
it come along.
"""
bl_info = {
    'name': 'Hunter: The Reckoning - Redeemer models (.xgg)',
    'author': 'Hunter Redeemer recomp',
    'version': (0, 1, 0),
    'blender': (3, 6, 0),
    'location': 'File > Import > Hunter Redeemer model (.xgg)',
    'description': "Imports the game's character and weapon meshes with their skeletons and textures",
    'category': 'Import-Export',
}

try:
    import bpy
    from bpy.props import StringProperty
    from bpy_extras.io_utils import ImportHelper
except ImportError:  # outside Blender: the converter only
    bpy = None

if bpy:
    import os
    import tempfile

    from . import gltf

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

    def _menu(self, context):
        self.layout.operator(ImportXgg.bl_idname, text='Hunter Redeemer model (.xgg)')

    def register():
        bpy.utils.register_class(ImportXgg)
        bpy.types.TOPBAR_MT_file_import.append(_menu)

    def unregister():
        bpy.types.TOPBAR_MT_file_import.remove(_menu)
        bpy.utils.unregister_class(ImportXgg)
