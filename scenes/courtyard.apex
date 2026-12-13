# courtyard.apex
# Deuxieme scene du projet : une place pavee, lue sans taper une seule touche.
#   ApexEditor scenes/courtyard.apex
#   ApexSceneCheck scenes/courtyard.apex
#
# floor
quad 0 0 0 44 1 44 asphalt .78 .78 .80
quad 0 0.02 2 10 1 30 checker .88 .88 .90
# fountain
cylinder 0 0.7 0 8 1.4 8 metal .86 .87 .92
cylinder 0 2.4 0 1.6 3.4 1.6 metal .74 .76 .80
sphere 0 4.6 0 2 2 2 white .96 .96 .98
# columns
cylinder -9 3 3 2 6 2 metal .88 .89 .93
cylinder 9 3 3 2 6 2 metal .88 .89 .93
box -9 6.2 3 3 .6 3 metal .80 .82 .86
box 9 6.2 3 3 .6 3 metal .80 .82 .86
# crates: the model baked from models/crate.stl, exported from Forgent3D
crate 5.5 0.9 9 1.8 1.8 1.8 wood .92 .64 .52
crate 7 0.9 7.6 1.8 1.8 1.8 wood .68 .46 .30
crate -5.5 0.9 10 1.8 1.8 1.8 wood .68 .46 .30
# bench
box 0 0.45 13 7 0.6 1.8 wood .72 .50 .34
box 0 1.0 13.7 7 1.2 0.2 wood .72 .50 .34
# trees
cylinder -14 2.4 -2 1 4.8 1 wood .60 .40 .24
sphere -14 5.8 -2 6 4.4 6 grass .72 .94 .72
cylinder 14 2.4 -2 1 4.8 1 wood .60 .40 .24
sphere 14 5.8 -2 6 4.4 6 grass .72 .94 .72
# back wall
box 0 4.5 -20 40 9 1.2 brick .90 .62 .50
box 0 9.4 -20 42 .8 1.6 metal .84 .85 .88
